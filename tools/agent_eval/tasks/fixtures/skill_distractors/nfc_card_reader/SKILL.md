---
{
  "name": "nfc_card_reader",
  "description": "Read NFC tags and access cards and trigger actions per card. Requires a PN532 module."
}
---

# NFC Card Reader

Polls a PN532 over I2C for ISO14443A cards and maps card UIDs to actions.

## Prerequisites

- A PN532 on I2C address `0x24`.

If no PN532 answers at `0x24`, tell the user the module is required.
