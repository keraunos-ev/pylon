#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hermes.h"
#include "talos.h"

/*
 * LFSM-UC (Limited Frequency Sensitive Mode - Underfrequency) local grid curtailment:
 * - Threshold: 49.8 Hz (49800 mHz)
 * - Droop: 5% (2500 mHz full-scale on 50.0 Hz nominal)
 * - Response time: <= 500 ms
 * - Clamps positive charging power via min(ocpp_limit_w, lfsm_uc_limit_w).
 *   Negative V2X discharge limits (e.g. -7400 W) naturally win min() to support grid recovery.
 */
static int32_t pylon_lfsm_uc_limit_w(
    int32_t grid_freq_mhz,
    int32_t rated_power_w,
    uint32_t response_time_ms
) {
    assert(response_time_ms <= 500U);
    if (grid_freq_mhz >= 49800) {
        return rated_power_w;
    }
    int64_t delta_mhz = (int64_t)(49800 - grid_freq_mhz);
    int64_t curtail_w = ((int64_t)rated_power_w * delta_mhz) / 2500;
    int64_t limit_w = (int64_t)rated_power_w - curtail_w;
    if (limit_w < 0) {
        limit_w = 0;
    }
    return (int32_t)limit_w;
}

/*
 * CharIN-aligned EVSE display payload:
 * Includes: elapsed time, delivered kWh, power (kW), DC SoC (%), cost, and AFIR tariff text.
 * Excludes: DC voltage, DC current, and remaining time to 80%/100% SoC.
 */
typedef struct PylonCharinDisplay {
    uint32_t elapsed_s;
    uint32_t delivered_wh;
    int32_t power_w;
    uint8_t dc_soc_pct;
    int64_t cost_milli;
    char tariff_msg[129];
} PylonCharinDisplay;

static void pylon_format_charin_display(
    const PylonCharinDisplay *disp,
    char *out,
    size_t out_cap
) {
    assert(disp != NULL && out != NULL && out_cap > 0);
    double energy_kwh = (double)disp->delivered_wh / 1000.0;
    double power_kw = (double)disp->power_w / 1000.0;
    double cost_eur = (double)disp->cost_milli / 1000.0;
    int n = snprintf(
        out,
        out_cap,
        "elapsed=%us energy=%.2fkWh power=%.2fkW soc=%u%% cost=%.2fEUR tariff=\"%s\"",
        disp->elapsed_s,
        energy_kwh,
        power_kw,
        (unsigned int)disp->dc_soc_pct,
        cost_eur,
        disp->tariff_msg
    );
    assert(n > 0 && (size_t)n < out_cap);
}

int main(void) {
    /* 1. Initialize Hermes (OCPP 2.1) & Talos (ISO 15118-20) */
    HermesCs cs;
    HermesConfig hcfg = {
        .subprotocol = HERMES_SUBPROTOCOL_OCPP21,
        .model = "Pylon-C11",
        .vendor_name = "Keraunos",
        .default_heartbeat_interval_s = 30,
    };
    assert(hermes_cs_init(&cs, &hcfg) == HERMES_STATUS_OK);
    assert(hermes_cs_on_ws_connected(&cs, 1000) == HERMES_STATUS_OK);

    TalosConfig tcfg;
    memset(&tcfg, 0, sizeof(tcfg));
    tcfg.enabled_protocols_mask = TALOS_PROTO_ISO20_DC | TALOS_PROTO_ISO20_AC;
    tcfg.sap_timeout_ms = 20000;
    tcfg.sequence_timeout_ms = 60000;
    TalosHandle *secc = talos_create(&tcfg);
    assert(secc != NULL);

    TalosAcConfig ac_cfg;
    memset(&ac_cfg, 0, sizeof(ac_cfg));
    ac_cfg.three_phase = true;
    ac_cfg.bpt_supported = true;
    ac_cfg.dynamic_mode_supported = true;
    ac_cfg.nominal_voltage_mv = 230000;
    ac_cfg.nominal_frequency_mhz = 50000;
    ac_cfg.max_current_ma = 32000;
    ac_cfg.max_charge_power_w = 11000;
    ac_cfg.min_charge_power_w = 1380;
    ac_cfg.max_discharge_power_w = 7400;
    ac_cfg.min_discharge_power_w = 1380;
    assert(talos_configure_ac(secc, &ac_cfg) == TALOS_OK);

    uint8_t tx[2048];
    size_t tx_len = 0;

    /* 2. BootNotification -> Accepted */
    assert(hermes_cs_poll_tx(&cs, tx, sizeof(tx) - 1, &tx_len) == HERMES_STATUS_OK);
    tx[tx_len] = '\0';
    assert(strstr((const char *)tx, "\"BootNotification\"") != NULL);

    const char *boot_resp =
        "[3,\"msg-1\",{\"currentTime\":\"2026-12-15T20:00:00Z\",\"interval\":30,\"status\":\"Accepted\"}]";
    assert(hermes_cs_feed_rx(&cs, (const uint8_t *)boot_resp, strlen(boot_resp), 1100) == HERMES_STATUS_OK);

    const char *evse_status = "Available";
    printf("[pylon] Boot Accepted | StatusNotification: %s\n", evse_status);

    /* 3. CSMS RequestStartTransaction -> Start TransactionEvent */
    const char *req_start =
        "[2,\"csms-1\",\"RequestStartTransaction\",{\"remoteStartId\":42,\"evseId\":1,\"idToken\":{\"idToken\":\"APP-USER-1\",\"type\":\"Central\"}}]";
    assert(hermes_cs_feed_rx(&cs, (const uint8_t *)req_start, strlen(req_start), 1500) == HERMES_STATUS_OK);
    assert(hermes_cs_poll_tx(&cs, tx, sizeof(tx) - 1, &tx_len) == HERMES_STATUS_OK);
    tx[tx_len] = '\0';
    assert(strstr((const char *)tx, "\"Accepted\"") != NULL);

    evse_status = "Occupied";
    assert(hermes_cs_start_tx(&cs, 1, 1, "APP-USER-1", 0, 2000) == HERMES_STATUS_OK);
    assert(hermes_cs_poll_tx(&cs, tx, sizeof(tx) - 1, &tx_len) == HERMES_STATUS_OK);
    tx[tx_len] = '\0';
    assert(strstr((const char *)tx, "\"TransactionEvent\"") != NULL);
    assert(strstr((const char *)tx, "\"Started\"") != NULL);
    printf("[pylon] StatusNotification: %s | TransactionEvent(Started)\n", evse_status);

    /* 4. Talos ISO 15118-20 TLS 1.3 SAP + Bridge EV Charging Needs into Hermes */
    TalosTlsSessionProfile tls_prof = {
        .security = TALOS_TRANSPORT_TLS13,
        .cipher_suite = TALOS_TLS_CIPHER_AES_256_GCM_SHA384,
        .named_group = TALOS_TLS_GROUP_SECP521R1,
        .middlebox_compat_disabled = true,
    };
    assert(talos_start_session_with_tls_profile(secc, &tls_prof, 2100) == TALOS_OK);

    static const uint8_t sap_req[] = {
        0x01, 0xFE, 0x80, 0x01, 0x00, 0x00, 0x00, 0x25, 0x80, 0x00,
        0xF3, 0xAB, 0x93, 0x71, 0xD3, 0x4B, 0x9B, 0x79, 0xD3, 0x9B,
        0xA3, 0x21, 0xD3, 0x4B, 0x9B, 0x79, 0xD1, 0x89, 0xA9, 0x89,
        0x89, 0xC1, 0xD1, 0x69, 0x91, 0x81, 0xD2, 0x22, 0x18, 0x01,
        0x00, 0x00, 0x00, 0x00, 0x40
    };
    assert(talos_feed_input(secc, sap_req, sizeof(sap_req), 2150) == TALOS_OK);
    uint8_t v2g_tx[256];
    size_t v2g_tx_len = 0;
    assert(talos_poll_output(secc, v2g_tx, sizeof(v2g_tx), &v2g_tx_len) == TALOS_OK);
    assert(v2g_tx_len > 8);

    TalosEvent tev;
    bool negotiated = false;
    while (talos_poll_event(secc, &tev) == TALOS_OK) {
        if (tev.kind == TALOS_EVENT_PROTOCOL_NEGOTIATED) {
            negotiated = true;
        }
    }
    assert(negotiated);

    HermesEvChargingNeeds needs = {
        .evse_id = 1,
        .transfer_mode = HERMES_TRANSFER_DC_BPT,
        .max_power_w = 11000,
        .min_power_w = -7400,
        .target_energy_wh = 42000,
        .max_schedule_tuples = 2,
    };
    assert(hermes_cs_send_ev_charging_needs(&cs, &needs) == HERMES_STATUS_OK);
    assert(hermes_cs_poll_tx(&cs, tx, sizeof(tx) - 1, &tx_len) == HERMES_STATUS_OK);
    tx[tx_len] = '\0';
    assert(strstr((const char *)tx, "\"NotifyEVChargingNeeds\"") != NULL);

    /* 5. OCPP Smart Charging (+11000 W) + LFSM-UC Curtailment (< 49.8 Hz) -> Talos */
    const char *sc_charge =
        "[2,\"sc-1\",\"SetChargingProfile\",{\"evseId\":1,\"chargingProfile\":{\"id\":1,\"stackLevel\":1,\"chargingProfilePurpose\":\"TxDefaultProfile\",\"chargingProfileKind\":\"Relative\",\"chargingSchedule\":[{\"id\":1,\"chargingRateUnit\":\"W\",\"chargingSchedulePeriod\":[{\"startPeriod\":0,\"limit\":11000,\"numberPhases\":3}]}]}}]";
    assert(hermes_cs_feed_rx(&cs, (const uint8_t *)sc_charge, strlen(sc_charge), 3000) == HERMES_STATUS_OK);
    assert(hermes_cs_poll_tx(&cs, tx, sizeof(tx) - 1, &tx_len) == HERMES_STATUS_OK);
    tx[tx_len] = '\0';
    assert(strstr((const char *)tx, "\"Accepted\"") != NULL);

    int32_t ocpp_limit_w = 0;
    assert(hermes_cs_effective_limit_w(&cs, 1, 3000, &ocpp_limit_w) == HERMES_STATUS_OK);
    assert(ocpp_limit_w == 11000);

    int32_t lfsm_limit_w = pylon_lfsm_uc_limit_w(49300, 11000, 250);
    assert(lfsm_limit_w == 8800);
    int32_t effective_w = (ocpp_limit_w < lfsm_limit_w) ? ocpp_limit_w : lfsm_limit_w;
    assert(effective_w == 8800);
    printf("[pylon] LFSM-UC (49.3 Hz, 250 ms): ocpp=%d W, lfsm=%d W -> effective=%d W\n",
           ocpp_limit_w, lfsm_limit_w, effective_w);

    TalosAcMeasurements meas;
    memset(&meas, 0, sizeof(meas));
    meas.present_active_power_l1_w = effective_w / 3;
    meas.present_active_power_l2_w = effective_w / 3;
    meas.present_active_power_l3_w = effective_w - 2 * (effective_w / 3);
    meas.present_voltage_mv = 230000;
    meas.present_current_ma = 12800;
    meas.rcd_fault = false;
    assert(talos_update_ac_measurements(secc, &meas, 3250) == TALOS_OK);
    assert(talos_set_ac_relay_state(secc, TALOS_CONTACTOR_CLOSED, 3250) == TALOS_OK);

    /* 6. OCPP V2X Discharge (-7400 W) -> Talos */
    const char *sc_v2x =
        "[2,\"sc-2\",\"SetChargingProfile\",{\"evseId\":1,\"chargingProfile\":{\"id\":2,\"stackLevel\":2,\"chargingProfilePurpose\":\"TxDefaultProfile\",\"chargingProfileKind\":\"Relative\",\"chargingSchedule\":[{\"id\":1,\"chargingRateUnit\":\"W\",\"chargingSchedulePeriod\":[{\"startPeriod\":0,\"limit\":-7400,\"numberPhases\":3}]}]}}]";
    assert(hermes_cs_feed_rx(&cs, (const uint8_t *)sc_v2x, strlen(sc_v2x), 4000) == HERMES_STATUS_OK);
    assert(hermes_cs_poll_tx(&cs, tx, sizeof(tx) - 1, &tx_len) == HERMES_STATUS_OK);
    tx[tx_len] = '\0';
    assert(strstr((const char *)tx, "\"Accepted\"") != NULL);

    assert(hermes_cs_effective_limit_w(&cs, 1, 4000, &ocpp_limit_w) == HERMES_STATUS_OK);
    assert(ocpp_limit_w == -7400);
    effective_w = (ocpp_limit_w < lfsm_limit_w) ? ocpp_limit_w : lfsm_limit_w;
    assert(effective_w == -7400);
    meas.present_active_power_l1_w = effective_w / 3;
    meas.present_active_power_l2_w = effective_w / 3;
    meas.present_active_power_l3_w = effective_w - 2 * (effective_w / 3);
    assert(talos_update_ac_measurements(secc, &meas, 4100) == TALOS_OK);
    printf("[pylon] V2X Discharge Active: %d W\n", effective_w);

    /* 7. AFIR SetDisplayMessage & CostUpdated + CharIN Display */
    const char *disp_msg =
        "[2,\"af-1\",\"SetDisplayMessage\",{\"message\":{\"id\":7,\"message\":{\"format\":\"UTF8\",\"content\":\"0.39 EUR/kWh\"}}}]";
    assert(hermes_cs_feed_rx(&cs, (const uint8_t *)disp_msg, strlen(disp_msg), 5000) == HERMES_STATUS_OK);
    assert(hermes_cs_poll_tx(&cs, tx, sizeof(tx) - 1, &tx_len) == HERMES_STATUS_OK);

    const char *cost_upd =
        "[2,\"af-2\",\"CostUpdated\",{\"totalCost\":1.64,\"transactionId\":\"tx-1\"}]";
    assert(hermes_cs_feed_rx(&cs, (const uint8_t *)cost_upd, strlen(cost_upd), 5100) == HERMES_STATUS_OK);
    assert(hermes_cs_poll_tx(&cs, tx, sizeof(tx) - 1, &tx_len) == HERMES_STATUS_OK);

    HermesDisplayMessage hdisp;
    HermesCostUpdate hcost;
    assert(hermes_cs_get_display_message(&cs, &hdisp) == HERMES_STATUS_OK);
    assert(hermes_cs_get_cost_update(&cs, &hcost) == HERMES_STATUS_OK);
    assert(hcost.total_cost_milli == 1640);

    PylonCharinDisplay charin = {
        .elapsed_s = 8,
        .delivered_wh = 4200,
        .power_w = effective_w,
        .dc_soc_pct = 62,
        .cost_milli = hcost.total_cost_milli,
    };
    snprintf(charin.tariff_msg, sizeof(charin.tariff_msg), "%s", hdisp.content);

    char disp_buf[256];
    pylon_format_charin_display(&charin, disp_buf, sizeof(disp_buf));
    assert(strstr(disp_buf, "elapsed=") != NULL);
    assert(strstr(disp_buf, "energy=") != NULL);
    assert(strstr(disp_buf, "power=") != NULL);
    assert(strstr(disp_buf, "soc=") != NULL);
    assert(strstr(disp_buf, "cost=") != NULL);
    assert(strstr(disp_buf, "volt") == NULL);
    assert(strstr(disp_buf, "curr") == NULL);
    assert(strstr(disp_buf, "80%") == NULL);
    assert(strstr(disp_buf, "100%") == NULL);
    printf("[pylon] CharIN Display: %s\n", disp_buf);

    /* 8. Signed OCMF TransactionEvent(Ended) & Clean Shutdown */
    HermesSignedMeterValue smv = {
        .signed_meter_data = "OCMF|{\"FV\":\"1.0\",\"GI\":\"KERAUNOS\",\"RD\":[{\"RV\":4.2,\"RU\":\"kWh\"}]}",
        .signing_method = "ECDSA-secp256r1-SHA256",
        .encoding_method = "OCMF",
        .public_key = "04AABBCCDD",
    };
    assert(hermes_cs_set_signed_meter_value(&cs, &smv) == HERMES_STATUS_OK);
    assert(hermes_cs_stop_tx(&cs, 4200, 10000) == HERMES_STATUS_OK);
    assert(hermes_cs_poll_tx(&cs, tx, sizeof(tx) - 1, &tx_len) == HERMES_STATUS_OK);
    tx[tx_len] = '\0';
    assert(strstr((const char *)tx, "\"Ended\"") != NULL);
    assert(strstr((const char *)tx, "\"signedMeterValue\"") != NULL);
    assert(strstr((const char *)tx, "\"OCMF\"") != NULL);
    printf("[pylon] TransactionEvent(Ended, OCMF) verified\n");

    assert(talos_set_ac_relay_state(secc, TALOS_CONTACTOR_OPEN, 10050) == TALOS_OK);
    talos_destroy(secc);
    printf("[pylon] PASS\n");
    return 0;
}
