# FloraSense — Smart Plant Monitoring & Automatic Irrigation

**Embedded Systems · IoT · Android Development · Artificial Intelligence · Cloud Integration**

FloraSense is a smart plant monitoring and automatic irrigation system that integrates an **ESP32-WROOM-32 controller**, environmental sensors, a user interface, and AI-generated plant care recommendations.

Originally developed as a web-based system in the **Robotics for Computer Science** course at **HIT – Holon Institute of Technology**, the project evolved into a native Android application with computer vision, botanical search, and generative AI.

The central design principle is to keep **irrigation control on the ESP32**, while the user interface and external AI services provide plant selection, recommendations, monitoring, and configuration.

## Project Evolution: V1 → V2

| Feature | V1 — Web + AI | V2 — Mobile + AI |
| --- | --- | --- |
| User interface | HTML / JavaScript web dashboard | Native Android app using Kotlin and Jetpack Compose |
| Plant selection | Select a plant type on the website | Identify a plant by photo or search by name |
| Computer vision | — | Pl@ntNet plant identification |
| Botanical database | — | Perenual API |
| Generative AI | OpenAI GPT-4o mini | OpenAI GPT-OSS-20B via Groq |
| Cloud architecture | AWS Amplify, API Gateway, AWS Lambda (Python) | Android integration with external services over HTTPS |
| AI recommendations | Two minimum thresholds: soil moisture and light | Four thresholds: minimum and maximum soil moisture and light |
| Controller communication | Local Wi-Fi / HTTP REST API | Local Wi-Fi / HTTP REST API (retained) |
| Disconnection handling | Autonomous irrigation on the ESP32 | Autonomous irrigation, connection retry, local draft and pending synchronization |
| Hardware assembly | Original electronic prototype | Re-soldered prototyping board and improved wiring organization |

## System Architecture

### V2 — Mobile + AI

```mermaid
flowchart LR
    subgraph Cloud["External cloud services"]
        PN["Pl@ntNet<br/>Computer vision"]
        PE["Perenual<br/>Botanical database"]
        GQ["Groq / GPT-OSS-20B<br/>Generative AI"]
    end

    APP["Android application<br/>Kotlin · Jetpack Compose"]
    ESP["ESP32-WROOM-32<br/>Local irrigation logic"]
    SEN["Environmental sensors"]
    LCD["20×4 LCD"]
    PUMP["Relay and water pump"]

    APP <-->|HTTPS| PN
    APP <-->|HTTPS| PE
    APP <-->|HTTPS| GQ
    APP <-->|Local Wi-Fi / HTTP REST API| ESP
    SEN --> ESP
    ESP --> LCD
    ESP --> PUMP
```

- **Cloud layer:** Plant recognition, botanical lookup, and AI-generated recommendations.
- **Application layer:** Coordinates API calls, plant selection, threshold review, monitoring, and synchronization with the controller.
- **Embedded layer:** Reads sensors, stores controller settings, drives the LCD and relay, and executes automatic irrigation locally.

Cloud requests require an internet connection; communication with the controller uses the local Wi-Fi network. Automatic watering does not depend on the internet, the application remaining open, or an AI response.

### V1 — Web + AI

```mermaid
flowchart LR
    W["Web dashboard<br/>HTML / JavaScript<br/>AWS Amplify"] <-->|HTTPS| API["Amazon API Gateway"]
    API <--> L["AWS Lambda<br/>Python"]
    L <-->|HTTPS| AI["OpenAI GPT-4o mini"]
    W <-->|Local Wi-Fi / HTTP REST API| E["ESP32 controller"]
```

V1 introduced plant-specific AI threshold recommendations through a serverless AWS architecture. V2 expands the software and AI capabilities while retaining the local embedded control concept.

## AI Models & Botanical Database

| Service | Role in FloraSense V2 | Published specifications |
| --- | --- | --- |
| [Pl@ntNet](https://identify.plantnet.org/en) | Computer vision: identifies candidate plant species from a user-provided photo and returns match scores | 70,000+ identifiable plant species worldwide; API supports up to 5 images of the same plant per request ([API documentation](https://my.plantnet.org/doc/api/identify)) |
| [Perenual API](https://perenual.com/docs/api) | Botanical database: searches plant records by name and returns selectable results | 10,000+ plant species in the published database |
| [GPT-OSS-20B](https://developers.openai.com/api/docs/models/gpt-oss-20b) via [Groq](https://console.groq.com/docs/model/openai/gpt-oss-20b) | Generative AI: converts the selected plant identity into structured growth recommendations | 21B parameters (3.6B active per token), Mixture of Experts (MoE) architecture, 131,072-token context window |

Species coverage and API capabilities are provider specifications; availability may vary by service plan.

### AI-to-Controller Workflow

```mermaid
flowchart TD
    A["Choose a plant photo"] --> B["Pl@ntNet identification"]
    C["Search by plant name"] --> D["Perenual botanical lookup"]
    B --> E["User selects and confirms plant"]
    D --> E
    E --> F["GPT-OSS-20B via Groq"]
    F --> G["Four recommended threshold values"]
    G --> H["User reviews, edits and confirms"]
    H --> I["Synchronize settings with ESP32 when connected"]
    I --> J["Local monitoring and automatic irrigation"]
```

The V2 recommendation contains four configurable values:

| Parameter | Unit |
| --- | --- |
| Minimum soil moisture | % |
| Maximum soil moisture | % |
| Minimum light intensity | lux |
| Maximum light intensity | lux |

Recommendations are editable estimates that can be adjusted to the plant, growing conditions, and sensor calibration. The ESP32 controls irrigation independently of the AI service.

## Android Application — V2

Developed using **Kotlin, Jetpack Compose, and Android Studio**.

- **Visual plant identification:** Capture or choose an image, inspect candidate species and model match scores, and confirm the correct plant.
- **Botanical search:** Search by common plant name and select a result with its scientific name.
- **Personalized configuration:** Generate AI recommendations, review and edit all four thresholds.
- **Environmental monitoring:** Display soil moisture, light intensity, temperature, humidity, reservoir status, and pump status when readings are available.
- **Controller integration:** Read saved settings, request updates, and provide manual pump controls.
- **Disconnection handling:** Retain a local configuration draft, indicate pending synchronization, retry connection attempts, and distinguish unavailable or stale readings from current measurements.

The ESP32 configuration remains authoritative. When a controller is disconnected, a local draft is not treated as an applied configuration. Manual pump start is disabled in the app when fresh readings and water availability are not confirmed.

## Electronics & Embedded Systems

| Component | Role |
| --- | --- |
| **ESP32-WROOM-32** | Sensor acquisition, local irrigation control, display updates, Wi-Fi and HTTP communication |
| **Capacitive soil-moisture sensor** | Analog soil-moisture measurement through ADC |
| **BH1750** | Light intensity measurement in lux via I²C |
| **BME280** | Air temperature and relative humidity measurement via I²C |
| **Float switch** | Detects water availability in the reservoir |
| **Active-LOW relay module** | Switches power to the DC water pump |
| **DC water pump** | Supplies water during irrigation |
| **20×4 LCD** | Displays local measurements and system status |

The original hardware design includes **four soil-moisture inputs and four relay channels**. The V1 firmware uses **one soil-moisture sensor and one relay-controlled pump**.

### Automatic Irrigation

1. Read the sensors and update the LCD and HTTP status.
2. Compare soil moisture with the configured minimum threshold.
3. Check reservoir water availability and the irrigation cooldown.
4. Activate the pump for **3 seconds** if the automatic watering conditions are met.
5. Wait **30 seconds** before another automatic watering cycle.

### V2 Hardware Enhancements

The original electronics were retained, while the circuit was reassembled and re-soldered on a perforated prototyping board. Component placement and wire routing were refined for a cleaner assembly and easier inspection, troubleshooting, and maintenance.

## Local Controller API

Both versions communicate with the controller over the local HTTP interface. The following table documents the V1 firmware endpoints.

| Method | Endpoint | Purpose |
| --- | --- | --- |
| `GET` | `/status` | Read system status |
| `GET` | `/sensors` | Read current sensor measurements |
| `GET` | `/settings` | Read saved threshold settings |
| `POST` | `/settings?soilMin=45&lightMin=60` | Update minimum soil-moisture and light thresholds |
| `POST` | `/pump?action=on` | Start a timed manual pump run |
| `POST` | `/pump?action=off` | Stop the pump and return to automatic mode |

In V1, `soilMin` accepts 0–100 (%) and `lightMin` accepts 0–100,000 lux as configuration values.

**V1 manual control:** The original firmware runs the pump for up to 3 seconds without the reservoir check used in automatic mode. V2 adds application-level controls for fresh readings and water availability.

## Technology Stack

| Layer | Technologies |
| --- | --- |
| Embedded | ESP32, C++, Arduino IDE, ADC, GPIO, I²C |
| Connectivity | Wi-Fi, HTTP REST API, JSON, HTTPS |
| V1 web | HTML, JavaScript, AWS Amplify |
| V1 serverless AI | Amazon API Gateway, AWS Lambda, Python, OpenAI GPT-4o mini |
| V2 mobile | Kotlin, Jetpack Compose, Android Studio |
| V2 AI and data | Pl@ntNet, Perenual API, OpenAI GPT-OSS-20B, Groq |

## Repository Structure

```text
florasense-smart-plant-monitoring-irrigation/
├── src/
│   ├── esp32/
│   │   ├── FloraSense_ESP32_V1/
│   │   └── FloraSense_ESP32_V2/
│   ├── Website/
│   │   ├── ai.html
│   │   └── index.html
│   └── aws_lambda/
│       └── lambda_function.py
├── docs/
│   ├── Component_Wiring_Diagram.jpeg
│   ├── Image_Documentation_V1.pdf
│   ├── Project_Summary_HE_V1.pdf
│   ├── Project_Summary_V1.pdf
│   ├── Project_Summary_V2.pdf
│   ├── System_Architecture_and_Enhancements_V2.pdf
│   ├── System_Wiring_Diagram.jpeg
│   └── Technical_Documentation_HE_V1.pdf
└── README.md
```

## Project Documentation & Demo

### V1 — Web + AI

- [Project Summary (English)](docs/Project_Summary_V1.pdf)
- [Project Summary (Hebrew)](docs/Project_Summary_HE_V1.pdf)
- [Original Technical Documentation (Hebrew)](docs/Technical_Documentation_HE_V1.pdf)
- [Original Project Demonstration Video](https://www.youtube.com/watch?v=kOMgph83rLc)

### V2 — Mobile + AI

- [Project Summary — V2 (Mobile + AI)](docs/Project_Summary_V2.pdf)
- [System Architecture & Enhancements — V2](docs/System_Architecture_and_Enhancements_V2.pdf)

The V2 documents supplement the original technical documentation, which remains the reference for the core electronics and V1 implementation.

### Hardware Documentation

- [Image Documentation — V1](docs/Image_Documentation_V1.pdf)
- [Component Wiring Diagram](docs/Component_Wiring_Diagram.jpeg)
- [System Wiring Diagram](docs/System_Wiring_Diagram.jpeg)

## Contributors

- **Yosef Yosef**
- **Ziv Ashkenazi**
