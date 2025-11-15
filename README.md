# solis-esp8266-mitm
ManInTheMiddle with Solis inverter and SDM120CT meter. Allow to manipulate active power feedback

ESP8266 Solis ↔ SDM120CT MITM with MQTT Power Control

A bidirectional Modbus MITM gateway for Solis inverters and SDM120CT energy meters, with MQTT-based power manipulation.

📘 Overview
This project implements a Man-In-The-Middle (MITM) Modbus RTU bridge between a Solis solar inverter and an SDM120CT energy meter, using an ESP8266 Wemos D1 Mini.
The ESP8266 transparently forwards all communication between inverter and meter, but also:
✅ Features

Reads meter data (Current, Active Power, Apparent Power, Reactive Power, Power Factor)

Rewrites selected registers before forwarding them to the inverter

Power override is controlled via MQTT using:

MOLTIPLICATORE (multiplier)

OFFSET

SWITCH (enable/disable modification)

When inverter is silent for >5s, the ESP8266 enters autopoll mode and actively polls the SDM120 meter to keep the data updated

All meter readings and inverter-sent values are published via MQTT

Full hexadecimal frame logging to home/solis/log

Serial monitor debugging

Glitch-filtered power readings (prevents momentary zero spikes)

🔧 Hardware Requirements
Required Components

ESP8266 Wemos D1 Mini

Solis inverter with RS485 communication

SDM120CT energy meter (Modbus RTU)

Two RS485 transceivers

One for inverter side

One for meter side

🔌 Pinout (ESP8266 Wemos D1 Mini)
const uint8_t INV_RX_PIN   = 13; // D7
const uint8_t INV_TX_PIN   = 4;  // D2
const uint8_t METER_RX_PIN = 14; // D5
const uint8_t METER_TX_PIN = 12; // D6
const uint8_t PIN_DE_INV   = 5;  // D1
const uint8_t PIN_DE_METER = 2;  // D4


Each RS485 transceiver uses its own DE/RE line to control transmission.

📡 MQTT Configuration

These topics control the behavior:

Control
Topic	Payload	Description
home/solis/cmd/multiplier	float	Sets the power multiplier
home/solis/cmd/offset	float	Sets the power offset
home/solis/cmd/switch	0 or 1	Enables/disables power modification
Data Output
Topic	Description
home/solis/meter/*	Live real meter values
home/solis/inverter/*	Values sent to inverter (modified or not)
home/solis/log	Hexadecimal Modbus TX logs
🧠 Power Manipulation Logic

The system does NOT replace the meter power value.
Instead, it computes:

P_modified = (P_meter * multiplicatore) + offset


This modified value is inserted into the Modbus response frame only when:

switch == 1


When disabled (switch=0), all traffic is forwarded unmodified.

🤖 Autopoll Mode

When the inverter does not communicate for more than 5 seconds, the ESP8266:

Switches RS485 transceiver to meter direction

Actively polls SDM120 registers

Updates the internal variables

Applies multiplier/offset if switch == 1

Publishes all values to MQTT

Sends the modified/generated data to the inverter

As soon as inverter traffic resumes, autopoll stops automatically.

🧲 Dependencies

Install the following libraries:

Arduino Libraries

EspSoftwareSerial
https://github.com/plerup/espsoftwareserial

reaper7 / SDM_Energy_Meter
https://github.com/reaper7/SDM_Energy_Meter

PubSubClient (MQTT)

ESP8266WiFi

🔧 Build Notes

Use ESP8266 core 3.1.2 or newer

SoftwareSerial must use the EspSoftwareSerial implementation

Ensure RS485 DE/RE lines are handled correctly

Make sure both transceivers have separate DE lines, otherwise direction switching will collide

🪛 Troubleshooting
Power drops to zero momentarily

This sketch implements:

NAN/zero rejection

delta filtering

previous-value fallback

These prevent “zero glitches” that occur due to incomplete Modbus frames.

Inverter not communicating

Check RS485 wiring

Ensure DE/RE pins are not swapped

Verify common GND between all devices

📜 License

MIT License — feel free to modify, fork, or reuse.

🙌 Credits

This project was developed by Giorgio Scalici,  with ChatGPT assistance for code generation and debugging.

This project was developed by Giorgio Scalici, engineer and gear specialist, with ChatGPT assistance for code generation and debugging.
