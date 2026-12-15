# Keraunos — Pylon C11 EVSE Reference Controller

**Pylon** is a standalone **C11** (`-std=c11 -Wall -Wextra -Werror`) EVSE reference controller that links **`libtalos.a`** (ISO 15118-2/-20 SECC stack) and **`libhermes.a`** (OCPP 2.0.1 / 2.1 Charging Station stack) in a single deterministic superloop without coupling their Rust workspaces.

- **Home:** <https://github.com/keraunos-ev/pylon>
- **License:** Dual-licensed under Apache-2.0 ([LICENSE](LICENSE)) or MIT ([LICENSE-MIT](LICENSE-MIT)).

## Key Capabilities
- **Combined `Hermes` + `Talos` Superloop:** Drives OCPP 2.0.1/2.1 (`BootNotification`, `StatusNotification`, `RequestStartTransaction`, `SetChargingProfile`, `NotifyEVChargingNeeds`, `SetDisplayMessage`, `CostUpdated`, signed OCMF `TransactionEvent`) alongside ISO 15118-20 (`talos_start_session_with_tls_profile`, AC/DC BPT).
- **LFSM-UC Local Grid Curtailment:** Clamps active charging power via `min(ocpp_limit_w, lfsm_uc_limit_w)` when grid frequency drops below `49.8 Hz` (5% droop, `<= 0.5 s` response), while allowing V2X negative discharge limits (`-7400 W`) to support grid recovery.
- **CharIN Display Struct (`PylonCharinDisplay`):** Surfaces elapsed time, delivered kWh, power (kW), DC SoC (%), and cost, while explicitly excluding DC voltage, DC current, and remaining time to 80%/100% SoC.

## Quickstart
```bash
# Ensure ../open-secc (talos-ffi) and ../hermes (hermes-ffi) are built:
make clean test
```
