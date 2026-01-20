#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include "esp_heap_caps.h"
#include <ArduCAM.h>
#include "memorysaver.h"

#ifdef swap
#undef swap
#endif

#include <vector>

#ifndef OV5642_MINI_5MP_PLUS
#error "Enable OV5642_MINI_5MP_PLUS in libraries/ArduCAM/memorysaver.h"
#endif

static constexpr int PIN_SPI_MOSI = 11;
static constexpr int PIN_SPI_MISO = 13;
static constexpr int PIN_SPI_SCK = 12;
static constexpr int PIN_CAM_CS = 10;
static constexpr int PIN_I2C_SDA = 8;
static constexpr int PIN_I2C_SCL = 9;

// Capture settings
static constexpr uint16_t JPEG_SIZE = OV5642_320x240;
static constexpr uint32_t CAPTURE_TIMEOUT_MS = 3000;
static constexpr size_t MAX_FRAME_BYTES = 400 * 1024;

// Model input size
static constexpr int MODEL_INPUT_WIDTH = 48;
static constexpr int MODEL_INPUT_HEIGHT = 48;
static constexpr int MODEL_INPUT_SIZE = MODEL_INPUT_WIDTH * MODEL_INPUT_HEIGHT;

static constexpr uint32_t GAME_INTERVALS = 3000;

// Override Edge Impulse memory allocation to use PSRAM
extern "C" void *ei_malloc(size_t size)
{
    void *ptr = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ptr)
        ptr = heap_caps_malloc(size, MALLOC_CAP_DEFAULT);
    return ptr;
}

extern "C" void *ei_calloc(size_t nitems, size_t size)
{
    void *ptr = heap_caps_calloc(nitems, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ptr)
        ptr = heap_caps_calloc(nitems, size, MALLOC_CAP_DEFAULT);
    return ptr;
}

extern "C" void ei_free(void *ptr)
{
    if (ptr)
        heap_caps_free(ptr);
}

#include <thegenio-project-1_inferencing.h>

ArduCAM camera(OV5642, PIN_CAM_CS);
std::vector<uint8_t> jpegBuffer;
float *features = nullptr;
uint32_t lastClassifyTime = 0;

bool initCamera()
{
    Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
    Wire.setClock(400000);

    SPI.begin(PIN_SPI_SCK, PIN_SPI_MISO, PIN_SPI_MOSI, PIN_CAM_CS);
    SPI.setFrequency(4000000);
    pinMode(PIN_CAM_CS, OUTPUT);
    digitalWrite(PIN_CAM_CS, HIGH);

    camera.write_reg(ARDUCHIP_TEST1, 0x55);
    if (camera.read_reg(ARDUCHIP_TEST1) != 0x55)
    {
        Serial.println("[ERR] SPI test failed (TEST1 register)");
        return false;
    }

    uint8_t vid = 0, pid = 0;
    camera.rdSensorReg16_8(OV5642_CHIPID_HIGH, &vid);
    camera.rdSensorReg16_8(OV5642_CHIPID_LOW, &pid);
    if (vid != 0x56 || pid != 0x42)
    {
        Serial.printf("[ERR] OV5642 not detected (vid=0x%02X pid=0x%02X)\n", vid, pid);
        return false;
    }

    camera.set_format(JPEG);
    camera.InitCAM();
    delay(100);
    camera.write_reg(ARDUCHIP_TIM, VSYNC_LEVEL_MASK);
    camera.OV5642_set_JPEG_size(JPEG_SIZE);
    delay(1000);
    camera.clear_fifo_flag();

    // dummy capture to wake sensor
    camera.flush_fifo();
    camera.start_capture();
    delay(500);
    camera.clear_fifo_flag();

    return true;
}

bool captureJpeg()
{
    camera.write_reg(ARDUCHIP_FIFO, FIFO_CLEAR_MASK);
    camera.write_reg(ARDUCHIP_FIFO, FIFO_RDPTR_RST_MASK);
    camera.write_reg(ARDUCHIP_FIFO, FIFO_WRPTR_RST_MASK);
    camera.flush_fifo();
    camera.clear_fifo_flag();
    delay(5);
    camera.start_capture();

    const uint32_t startMs = millis();
    while (!(camera.read_reg(ARDUCHIP_TRIG) & CAP_DONE_MASK))
    {
        if (millis() - startMs > CAPTURE_TIMEOUT_MS)
        {
            Serial.println("[ERR] Capture timeout");
            return false;
        }
        delay(1);
    }
    delay(10);

    uint32_t length = camera.read_fifo_length();
    if (length == 0 || length >= MAX_FRAME_BYTES)
    {
        Serial.printf("[ERR] Bad frame length: %lu\n", (unsigned long)length);
        camera.clear_fifo_flag();
        return false;
    }

    jpegBuffer.resize(length + 2);
    camera.CS_LOW();
    camera.set_fifo_burst();
    for (uint32_t i = 0; i < length + 2; ++i)
    {
        jpegBuffer[i] = SPI.transfer(0x00);
    }
    camera.CS_HIGH();
    camera.clear_fifo_flag();

    int jpegStart = -1;
    for (size_t i = 0; i < jpegBuffer.size() - 1; i++)
    {
        if (jpegBuffer[i] == 0xFF && jpegBuffer[i + 1] == 0xD8)
        {
            jpegStart = i;
            break;
        }
    }

    if (jpegStart > 0)
    {
        jpegBuffer.erase(jpegBuffer.begin(), jpegBuffer.begin() + jpegStart);
    }
    else if (jpegStart == -1)
    {
        return false;
    }

    // Find JPEG end marker (FFD9)
    for (size_t i = jpegBuffer.size() - 2; i > 0; i--)
    {
        if (jpegBuffer[i] == 0xFF && jpegBuffer[i + 1] == 0xD9)
        {
            jpegBuffer.resize(i + 2);
            break;
        }
    }

    return true;
}

#include <JPEGDEC.h>

JPEGDEC jpeg;
uint8_t *rgbBuffer = nullptr;
static const int RGB_BUFFER_WIDTH = 320;
static const int RGB_BUFFER_HEIGHT = 240;

int jpegDrawCallback(JPEGDRAW *pDraw)
{
    uint16_t *src = pDraw->pPixels;

    for (int y = 0; y < pDraw->iHeight; y++)
    {
        for (int x = 0; x < pDraw->iWidth; x++)
        {
            int destX = pDraw->x + x;
            int destY = pDraw->y + y;

            // Bounds check
            if (destX >= RGB_BUFFER_WIDTH || destY >= RGB_BUFFER_HEIGHT)
            {
                src++;
                continue;
            }

            uint16_t rgb565 = *src++;
            uint8_t r = ((rgb565 >> 11) & 0x1F) << 3;
            uint8_t g = ((rgb565 >> 5) & 0x3F) << 2;
            uint8_t b = (rgb565 & 0x1F) << 3;

            int idx = (destY * RGB_BUFFER_WIDTH + destX) * 3;
            rgbBuffer[idx] = r;
            rgbBuffer[idx + 1] = g;
            rgbBuffer[idx + 2] = b;
        }
    }

    return 1;
}

bool decodeJpegToRgb()
{
    if (!jpeg.openRAM((uint8_t *)jpegBuffer.data(), jpegBuffer.size(), jpegDrawCallback))
    {
        Serial.println("[ERR] Failed to open JPEG");
        return false;
    }

    if (!jpeg.decode(0, 0, 0))
    {
        Serial.println("[ERR] JPEG decode failed");
        jpeg.close();
        return false;
    }

    jpeg.close();
    return true;
}

void resizeToRgbFeatures()
{
    float scaleX = (float)RGB_BUFFER_WIDTH / MODEL_INPUT_WIDTH;
    float scaleY = (float)RGB_BUFFER_HEIGHT / MODEL_INPUT_HEIGHT;

    for (int y = 0; y < MODEL_INPUT_HEIGHT; y++)
    {
        for (int x = 0; x < MODEL_INPUT_WIDTH; x++)
        {
            int srcX = (int)(x * scaleX);
            int srcY = (int)(y * scaleY);

            if (srcX >= RGB_BUFFER_WIDTH)
                srcX = RGB_BUFFER_WIDTH - 1;
            if (srcY >= RGB_BUFFER_HEIGHT)
                srcY = RGB_BUFFER_HEIGHT - 1;

            int srcIdx = (srcY * RGB_BUFFER_WIDTH + srcX) * 3;
            uint8_t r = rgbBuffer[srcIdx];
            uint8_t g = rgbBuffer[srcIdx + 1];
            uint8_t b = rgbBuffer[srcIdx + 2];

            // Pack RGB as 0x00RRGGBB for Edge Impulse
            uint32_t pixel = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
            features[y * MODEL_INPUT_WIDTH + x] = (float)pixel;
        }
    }
}

int raw_feature_get_data(size_t offset, size_t length, float *out_ptr)
{
    memcpy(out_ptr, features + offset, length * sizeof(float));
    return 0;
}

enum class Gesture
{
    ROCK,
    PAPER,
    SCISSORS,
    UNKNOWN
};

Gesture runClassification()
{
    ei_impulse_result_t result = {0};
    signal_t features_signal;
    features_signal.total_length = MODEL_INPUT_SIZE;
    features_signal.get_data = &raw_feature_get_data;

    EI_IMPULSE_ERROR res = run_classifier(&features_signal, &result, false);
    if (res != EI_IMPULSE_OK)
    {
        Serial.printf("[ERR] Classifier error: %d\n", res);
        return Gesture::UNKNOWN;
    }

    // Find best prediction
    float maxValue = 0;
    int maxIndex = 0;

    for (uint16_t i = 0; i < EI_CLASSIFIER_LABEL_COUNT; i++)
    {
        Serial.printf("  %s: %.5f\n", result.classification[i].label, result.classification[i].value);
        if (result.classification[i].value > maxValue)
        {
            maxValue = result.classification[i].value;
            maxIndex = i;
        }
    }

    const char *label = result.classification[maxIndex].label;
    if (strcmp(label, "rock") == 0)
        return Gesture::ROCK;
    if (strcmp(label, "paper") == 0)
        return Gesture::PAPER;
    if (strcmp(label, "scissors") == 0)
        return Gesture::SCISSORS;
    return Gesture::UNKNOWN;
}

Gesture captureAndClassify()
{
    if (!captureJpeg())
    {
        Serial.println("[ERR] Failed to capture JPEG");
        return Gesture::UNKNOWN;
    }

    if (!decodeJpegToRgb())
    {
        Serial.println("[ERR] Failed to decode JPEG");
        return Gesture::UNKNOWN;
    }

    resizeToRgbFeatures();
    return runClassification();
}

#include <LiquidCrystal.h>
// LCD setup: RS, E, D4, D5, D6, D7
LiquidCrystal lcd(1, 2, 3, 4, 5, 6);

int playerScore = 0;
int mcuScore = 0;

void setup()
{
    Serial.begin(115200);
    delay(2000);

    Serial.printf("Free heap: %d | Free PSRAM: %d\n", ESP.getFreeHeap(), ESP.getFreePsram());

    // Allocate buffers in PSRAM
    features = (float *)heap_caps_malloc(MODEL_INPUT_SIZE * sizeof(float), MALLOC_CAP_SPIRAM);
    rgbBuffer = (uint8_t *)heap_caps_malloc(RGB_BUFFER_WIDTH * RGB_BUFFER_HEIGHT * 3, MALLOC_CAP_SPIRAM);

    if (!features || !rgbBuffer)
    {
        Serial.println("[ERR] Failed to allocate buffers!");
        while (1)
            delay(1000);
    }

    if (!initCamera())
    {
        Serial.println("[ERR] Camera init failed!");
        while (1)
            delay(1000);
    }

    Serial.println("Ready!\n");
    lastClassifyTime = millis() - GAME_INTERVALS;

    lcd.begin(16, 2);
    randomSeed(1231234123);

    lcd.setCursor(0, 0);
    lcd.print("RPS Test Ready!");
    lcd.setCursor(0, 1);
    lcd.print("Type Rock/Paper");
}

// Generate random MCU choice
Gesture getMCUChoice()
{
    int r = random(3);
    switch (r)
    {
    case 0:
        return Gesture::ROCK;
    case 1:
        return Gesture::PAPER;
    case 2:
        return Gesture::SCISSORS;
    }
    return Gesture::ROCK;
}

int roundWinner(Gesture player, Gesture mcu)
{
    if (player == mcu)
        return 0; // tie
    if ((player == Gesture::ROCK && mcu == Gesture::SCISSORS) ||
        (player == Gesture::PAPER && mcu == Gesture::ROCK) ||
        (player == Gesture::SCISSORS && mcu == Gesture::PAPER))
    {
        return 1;
    }
    return -1;
}

void displayScore()
{
    lcd.clear();
    lcd.setCursor(0, 1);
    lcd.print("P:");
    lcd.print(playerScore);
    lcd.print(" E:");
    lcd.print(mcuScore);
    lcd.print("   ");
}

void playRound()
{
    for (int i = 3; i >= 1; i--)
    {
        lcd.clear();
        lcd.setCursor(7, 0);
        lcd.print(i);
        delay(1000);
    }

    Gesture playerChoice = captureAndClassify();

    switch (playerChoice)
    {
    case Gesture::ROCK:
        Serial.println("Gesture: ROCK");
        break;
    case Gesture::PAPER:
        Serial.println("Gesture: PAPER");
        break;
    case Gesture::SCISSORS:
        Serial.println("Gesture: SCISSORS");
        break;
    default:
        Serial.println("Gesture: UNKNOWN");
        break;
    }
    Gesture mcuChoice = getMCUChoice();

    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("ESP: ");
    lcd.print(mcuChoice == Gesture::ROCK ? "ROCK" : mcuChoice == Gesture::PAPER ? "PAPER"
                                                                                : "SCISSORS");
    lcd.setCursor(0, 1);
    lcd.print("Player: ");
    lcd.print(playerChoice == Gesture::ROCK ? "ROCK" : playerChoice == Gesture::PAPER ? "PAPER"
                                                                                      : "SCISSORS");

    delay(1500); // show MCU choice

    int result = roundWinner(playerChoice, mcuChoice);
    if (result == 1)
        playerScore++;
    else if (result == -1)
        mcuScore++;

    displayScore();
    delay(1500); // show score
}

// Reset the match
void resetMatch()
{
    playerScore = 0;
    mcuScore = 0;
    lcd.clear();
    lcd.setCursor(0, 0);
    lcd.print("Match reset!");
    lcd.setCursor(0, 1);
    lcd.print("P:0 E:0");
    delay(1000); // show message briefly
}

// Check if match is over and reset after 5 seconds
void checkMatchOver()
{
    if (playerScore >= 3 || mcuScore >= 3)
    {
        lcd.clear();
        lcd.setCursor(0, 0);
        if (playerScore > mcuScore)
            lcd.print("Player won!");
        else
            lcd.print("ESP won!");

        lcd.setCursor(0, 1);
        lcd.print("Score ");
        lcd.print(playerScore);
        lcd.print("-");
        lcd.print(mcuScore);

        delay(5000); // wait 5 seconds before resetting
        resetMatch();
    }
}

void loop()
{
    if (millis() - lastClassifyTime >= GAME_INTERVALS)
    {
        lastClassifyTime = millis();

        playRound();
        checkMatchOver();
    }

    delay(100);
}
