Third-party code, Apache-2.0 (see LICENSE). Keep changes small so updates stay easy to compare.

| Files | Source |
| --- | --- |
| `uart_eth_modem.*` | `78/uart-eth-modem` 0.6.1 as changed in CloudZao/Metalio-E-INK4 (commit d12f481f) |
| `uart_uhci.*` | `78/uart-uhci` 0.2.2 |
| `iot_eth*` | `espressif/iot_eth` 0.1.0 |

Local changes: `.cc` renamed to `.cpp`, logs go through `modem_log.h`, and the log line with the
IMEI, ICCID and IMSI is removed.
