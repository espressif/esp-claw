---
{
  "name": "barcode_scanner",
  "description": "Scan product barcodes and QR codes with a GM65 scanner module and look up the items. Requires the GM65 module on UART."
}
---

# Barcode Scanner

Reads codes from a GM65 scanner over UART and keeps a scan history.

## Prerequisites

- A GM65 scanner on a free UART at 9600 baud.

If the scanner is not connected, tell the user the module is required.
