#!/usr/bin/env python3
"""M0-S: code corruption (mutations) — each one must make a test fail. Copy of main/ into a folder, edit, run.
An anchor is either a string (exact text) or a compiled regex (re.Pattern, used where the anchor sits next to a comment:
comments may change, the code does not)."""
import os, re, shutil, subprocess, sys, tempfile
ESP = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
MUT = [
 ('M-1 RESET interrupt does not disable the JTAG outputs', 'lines.c',
  '        gpio_ll_output_disable(&GPIO, PIN_TCK);\n        gpio_ll_output_disable(&GPIO, PIN_TMS);\n        gpio_ll_output_disable(&GPIO, PIN_TDI);\n', '', 'lines', 'jtag_preempt_off jread_off_edge'),
 ('S-2 RESET check step 512 bits', 'main.c', 'if ((i & 255) == 255) {', 'if ((i & 511) == 511) {', 'lines', 'jread_off_edge jread_off_edge_fast'),
 ('S-2 RESET check step 1024 bits', 'main.c', 'if ((i & 255) == 255) {', 'if ((i & 1023) == 1023) {', 'lines', 'jread_off_edge jread_off_mid'),
 ('M-2 MISO window without checking s_flash_wr (fw=false)', 'spilink.c', 'const bool fw = s_flash_wr > 0;', 'const bool fw = false;', 'lines', 'take_preempt'),
 ('S-3 all sectors of a piece under one lock', 'upd_logic.c',
  '        while (U.erased < off + n) {\n            if (!upd_port_flash_take()) { U.busy++; return UPD_IGNORED; }\n            e = upd_port_ota_erase(U.erased) ? UPD_E_WRITE : UPD_OK;\n            upd_port_flash_give();',
  '        if (U.erased < off + n && !upd_port_flash_take()) { U.busy++; return UPD_IGNORED; }\n        for (bool tk = U.erased < off + n; U.erased < off + n; ) {\n            e = upd_port_ota_erase(U.erased) ? UPD_E_WRITE : UPD_OK;\n            if (U.erased + UPD_SECTOR >= off + n && tk) upd_port_flash_give();', 'upd', ''),
 ('S-3 erase inside esp_ota_write (OTA_WITH_SEQUENTIAL_WRITES)', 'upd_esp.c',
  'return esp_ota_begin(s_upd_dst, UPD_SECTOR, &s_upd_ota) != ESP_OK;', 'return esp_ota_begin(s_upd_dst, OTA_WITH_SEQUENTIAL_WRITES, &s_upd_ota) != ESP_OK;', 'lines', 'miso_vs_flash'),
 ('Lin-6 M0-B flash write bypassing flash_wr_take', 'upd_esp.c', '    if (flash_wr_take()) return true;', '    s_flash_wr++; return true;', 'lines', 'miso_vs_flash'),
 ('M-3 /api/forget answers ok on an NVS error', 'main.c', '    if (nvs_set_home(NULL, NULL) != ESP_OK) {', '    if (nvs_set_home(NULL, NULL) != ESP_OK && 0) {', 'lines', 'nvs_fail'),
 ('Lin-7 TMS pull-up without checking RESET', 'lines.c', '    if (!gpio_ll_get_level(&GPIO, PIN_RESET)) gpio_ll_pullup_dis(&GPIO, PIN_TMS);\n    else if', '    if (0) gpio_ll_pullup_dis(&GPIO, PIN_TMS);\n    else if', 'lines', 'boot_off sleep_wake'),
 ('Lin-7 jtag_lines_take without checking RESET', 'main.c', '    if (!gpio_get_level(PIN_RESET)) {\n        s_ln_jtag_off++;', '    if (0) {\n        s_ln_jtag_off++;', 'lines', 'idcode_off_mid'),
 ('Lin-3 a crash does not release the lines', 'main.c', 'static void IRAM_ATTR pins_release_now(void)\n{', 'static void IRAM_ATTR pins_release_now(void)\n{ return;', 'lines', 'crash_btn_exc crash_jread_iwdt'),
 ('S-1 direct IO_MUX write: pull-up on CS in the MISO window', 'spilink.c', '    s_sl.windows++;\n', '    s_sl.windows++;\n    ((volatile uint32_t *)&IO_MUX)[PIN_CS] |= BIT(8);\n', 'lines', 'miso'),
 ('S-1 direct IO_MUX write: TMS pull-up at the end of JTAG without RESET', 'main.c', '    ln_cmd_clr(BIT(PIN_TCK) | BIT(PIN_TMS) | BIT(PIN_TDI));\n    ln_tms_pull_apply();', '    ln_cmd_clr(BIT(PIN_TCK) | BIT(PIN_TMS) | BIT(PIN_TDI));\n    ln_tms_pull_apply();\n    ((volatile uint32_t *)&IO_MUX)[PIN_TMS] |= BIT(8);', 'lines', 'idcode_off_mid'),
 ('No. 71 window close by selecting GPIO via the ROM (as 0.14.0)', 'spilink.c',
  '    gpio_ll_output_disable(&GPIO, PIN_MISO);\n    gpio_ll_matrix_out_default(&GPIO, PIN_MISO);\n    gpio_set_direction(PIN_MISO, GPIO_MODE_INPUT);\n    s_sl_window = false;',
  '    esp_rom_gpio_connect_out_signal(PIN_MISO, SIG_GPIO_OUT_IDX, false, false);\n    gpio_set_direction(PIN_MISO, GPIO_MODE_INPUT);\n    s_sl_window = false;', 'lines', 'miso_src'),
 ('No. 71 window open via gpio_set_direction(OUTPUT) (as 0.14.0)', 'spilink.c',
  re.compile(r'(    s_sl\.win_try\+\+;[^\n]*\n(?:[ \t]*//[^\n]*\n)*    gpio_set_direction\(PIN_MISO, GPIO_MODE_)INPUT\);'), r'\1OUTPUT);', 'lines', 'miso_src'),
 ('No. 80 RESET interrupt does not release MISO', 'lines.c', '    if (s_ln_cmd & BIT(PIN_MISO)) {',
  '    if (0) {', 'lines', 'miso_off_open'),
 ('R-1 RESET interrupt does not count edges', 'lines.c', '    s_ln_rst_edges++;', '', 'lines', 'miso_reset_pulse'),
 ('R-1 interrupt releases MISO only with RESET = 0 (as 0.14.1)', 'lines.c', '    if (s_ln_cmd & BIT(PIN_MISO)) {',
  '    if (!gpio_ll_get_level(&GPIO, PIN_RESET) && (s_ln_cmd & BIT(PIN_MISO))) {', 'lines', 'miso_reset_pulse'),
 ('R-1 MISO output enabled without checking the edges', 'spilink.c', '    const bool edge = s_ln_rst_edges != s_sl_rst0;',
  '    const bool edge = false;', 'lines', 'miso_reset_pulse'),
 ('R-1 edge snapshot at the start of sl_window_open, not when the frame is received', 'spilink.c',
  re.compile(r'(    esp_timer_stop\(s_sl_timer\);\n    if \(s_sl_window\) sl_window_close\(\);[^\n]*\n    if \(gpio_get_level\(PIN_RESET\) == 0\) return;)'),
  r'    s_sl_rst0 = s_ln_rst_edges;\n\1', 'lines', 'miso_reset_pulse'),
 ('No. 84 edge snapshot when the task picks up the result (as 9f08d24)', 'spilink.c',
  '            s_sl_rst0 = i < SL_QMAX ? s_sl_t_rst[i] : s_ln_rst_edges - 1;', '            s_sl_rst0 = s_ln_rst_edges;', 'lines', 'miso_reset_pulse'),
 ('No. 84 post_setup_cb not registered', 'spilink.c', '.post_setup_cb = sl_post_setup,', '.post_setup_cb = NULL,', 'lines', 'miso_reset_pulse'),   # M0.2: the registration line is different (post_trans_cb)
 # M0.1-B (review B2-1): reading RESET under the lock catches a falling edge the interrupt has not counted yet (the status bit has not reached
 # the processor) — scenario miso_off_irq_late (interrupt entry delayed by 5 us). The independent scenario rv_noisr_off caught it with
 # the interrupt service not working; since B2-2 the window does not open at all without the service, and rv_noisr_off now checks B2-2.
 ('No. 80 MISO output enabled without reading RESET', 'spilink.c', '    const bool on = s_sl_window && gpio_ll_get_level(&GPIO, PIN_RESET) && !edge && !noisr && !late;',
  '    const bool on = s_sl_window && !edge && !noisr && !late;', 'lines', 'miso_off_irq_late'),
 ('No. 80 MISO output enabled without reading RESET (both places)', 'spilink.c',
  ['    if (gpio_get_level(PIN_RESET) == 0) return;', '    const bool on = s_sl_window && gpio_ll_get_level(&GPIO, PIN_RESET) && !edge && !noisr && !late;'],
  ['    if (0) return;', '    const bool on = s_sl_window && !edge && !noisr && !late;'], 'lines', 'miso_off_irq_late miso_off_race'),
 ('B2-2 window opens without the GPIO interrupt service', 'spilink.c', '    const bool noisr = s_ln_isr_err != ESP_OK;',
  '    const bool noisr = false;', 'lines', 'rv_noisr_pulse rv_noisr_off'),
 # M0.2 (No. 85): frame 10 op 5 "ESP module restart"
 ('No. 85 op 5 without checking the button key', 'upd_logic.c', '    if (upd_port_fpga_busy() || key_held) return UPD_E_BUSY_FPGA;',
  '    if (upd_port_fpga_busy()) return UPD_E_BUSY_FPGA;', 'lines', 'op5_key'),
 ('No. 85 op 5 without checking the FPGA design load', 'upd_logic.c', '    if (upd_port_fpga_busy() || key_held) return UPD_E_BUSY_FPGA;',
  '    if (key_held) return UPD_E_BUSY_FPGA;', 'upd', ''),   # in the lines test a C4 load always has the key pressed — the logic test catches it
 ('No. 85 op 5 without checking the receive and the image', 'upd_logic.c',
  '    if (rx_state(U.st) || U.st == UPD_READY || U.st == UPD_APPLYING || upd_port_pending() || rx_busy) return UPD_E_BUSY_UPDATE;',
  '    if (upd_port_pending() || rx_busy) return UPD_E_BUSY_UPDATE;', 'lines', 'op5_update'),
 ('No. 85 op 5 without checking "on probation"', 'upd_logic.c',
  '    if (rx_state(U.st) || U.st == UPD_READY || U.st == UPD_APPLYING || upd_port_pending() || rx_busy) return UPD_E_BUSY_UPDATE;',
  '    if (rx_state(U.st) || U.st == UPD_READY || U.st == UPD_APPLYING || rx_busy) return UPD_E_BUSY_UPDATE;', 'upd', ''),
 ('No. 85 op 5 without checking the HTTP receive (s_ota_busy)', 'upd_logic.c', '|| upd_port_pending() || rx_busy) return UPD_E_BUSY_UPDATE;',
  '|| upd_port_pending()) return UPD_E_BUSY_UPDATE;', 'upd', ''),
 ('No. 85 op 5 with the lock taken (HTTP piece) — BUSY_OTHER', 'upd_esp.c', 'op == UPD_OP_RESTART && s_ota_busy ? UPD_E_BUSY_UPDATE : UPD_E_BUSY_OTHER',
  'UPD_E_BUSY_OTHER', 'lines', 'op5_lock'),
 ('No. 85 op 5 parsed by upd_frame10 (BAD_ARG, as 0.14.2)', 'upd_esp.c', '    else if (op == UPD_OP_RESTART) upd_op5(seq);',
  '    else if (0) upd_op5(seq);', 'lines', 'op5_restart'),
 ('No. 85 op 5 restart immediately, bypassing restart_later', 'upd_esp.c', '    vTaskDelay(pdMS_TO_TICKS(UPD_RST_EXTRA_MS));\n    restart_later(arg);',
  '    esp_restart();', 'lines', 'op5_restart'),
 ('No. 85 op 5 restart 0.5 s after parsing, not after the reply', 'upd_esp.c', '#define UPD_RST_EXTRA_MS 100', '#define UPD_RST_EXTRA_MS 0', 'lines', 'op5_restart'),
 # M0.2 (No. 89, No. 106): reply window age from the end of the frame transfer
 ('No. 89 window without the age check', 'spilink.c', '    const bool late = age < 0 || age > SL_REPLY_AGE_US;', '    const bool late = false;', 'lines', 'miso_late miso_c7_single'),
 ('No. 106 age from the task picking up the result, not from the end of the transfer', 'spilink.c',
  '            s_sl_rx_end = i < SL_QMAX ? s_sl_t_end[i] : 0;', '            s_sl_rx_end = esp_timer_get_time();', 'lines', 'miso_queue_age'),
 ('No. 106 age limit 3.1 s instead of 1 s', 'spilink.c', '#define SL_REPLY_AGE_US 1000000', '#define SL_REPLY_AGE_US 3100000', 'lines', 'miso_c7_single miso_late'),
 ('No. 89 post_trans_cb not registered', 'spilink.c', '.post_trans_cb = sl_post_trans}', '.post_trans_cb = NULL}', 'lines', 'miso'),
 # M1-A (ESP module spec 2.14 §5.3, §5.4; Ch-007; No. 114): hold key
 ('No. 114 rule 5.3 without the pin 6 control cell (an erased FPGA reads 1)', 'key_logic.c', 'return reset_on && id_ok && ctl6 == 0 && pin6 == 1;',
  'return reset_on && id_ok && pin6 == 1;', 'lines', 'key_fail_erased'),
 ('No. 114 rule 5.3 always releases', 'key_logic.c', 'return reset_on && id_ok && ctl6 == 0 && pin6 == 1;', 'return 1;', 'lines', 'key_fail_hold key_rule_nohold'),
 ('No. 114 rule 5.3 without IDCODE', 'key_logic.c', 'return reset_on && id_ok && ctl6 == 0 && pin6 == 1;', 'return reset_on && ctl6 == 0 && pin6 == 1;', 'key', ''),
 ('No. 114 end of a C4 load releases the key without the rule (as 0.14.3)', 'fpgaspi.c', '    const int kept = pressed && !key_rule_check();',
  '    const int kept = 0; btn_release(NULL);', 'lines', 'key_fail_hold'),
 ('No. 114 C4 key time limit from key_ms (timer, as 0.14.3)', 'fpgaspi.c', '    if (on) btn_press_hold();', '    if (on) btn_press(60000);', 'lines', 'key_fail_hold'),
 ('No. 114 load watcher releases the key on RESET = 0 for 2 ms (as 0.14.3)', 'fpgaspi.c', '    s_fl_abort = true;\n', '    s_fl_abort = true;\n    btn_release(NULL);\n', 'lines', 'key_pulse_mid_load c4_off_mid'),
 ('5.3 exception: 100 ms instead of 5 s', 'key_logic.h', '#define KEY_OFF_US    5000000LL', '#define KEY_OFF_US    100000LL', 'lines', 'key_pulse'),
 ('5.3 exception: without the RESET edge counter', 'key_logic.c', '    const int broken = edges_ok ? edges != k->edges : (prev && now - prev > KEY_GAP_US);',
  '    const int broken = !edges_ok && prev && now - prev > KEY_GAP_US;', 'lines', 'key_pulse'),
 ('5.3 exception: the watcher does not release (RESET = 0 > 5 s)', 'main.c', '        btn_release(NULL);\n        s_key_off_rel++;', '        s_key_off_rel++;', 'lines', 'key_off_5s'),
 ('5.3 restart does not wait for the key (restart_later as 0.14.3)', 'main.c', '        const bool key = got && key_pressed();', '        const bool key = false;', 'lines', 'key_restart_wait restart_btn'),
 ('5.3 rollback does not wait for the key', 'main.c', '            (!key_pressed() || (fl_busy_give(), s_key_restart_wait++, false))) {\n            ESP_LOGE',
  '            (1 || (fl_busy_give(), s_key_restart_wait++, false))) {\n            ESP_LOGE', 'lines', 'key_rollback_wait rollback'),
 # M1-S: there is no restart without network (S3); the former M1-A mutation "restart without network does not wait for the key" is replaced: a restart
 # without network that waits for the key (as in the M1-A branch) must be caught by the key scenario key_netboot_wait
 ('S3/5.3 restart without network brought back, waiting for the key (M1-A before the merge)', 'main.c', '    if (act & NET_A_CONNECT) esp_wifi_connect();',
  '    if (act & NET_A_CONNECT) esp_wifi_connect();\n    if (!s_sta_connected && s_home_set && now - s_sta_lost_us > 900000000LL && !key_pressed()) esp_restart();', 'lines', 'key_netboot_wait'),
 ('5.3 sleep does not wait for the key watcher', 'main.c', '            if (!s_btn_hold && fl_busy_take()) sleep_now();', '            if (fl_busy_take()) sleep_now();', 'lines', 'key_sleep_glitch'),
 ('5.4 frame 10 op 6 not parsed (BAD_ARG)', 'upd_esp.c', '    if (op == UPD_OP_KEY_RELEASE) {', '    if (0) {', 'lines', 'key_rule_nohold'),
 ('5.4 /api/button/release not registered', 'main.c', '        {.uri = "/api/button/release", .method = HTTP_POST, .handler = h_button_release},',
  '', 'lines', 'key_cmd_http'),
 ('5.4 /api/button/release without a password', 'main.c', '    if (!auth_ok(req)) return ESP_OK;\n    const bool was = btn_cmd_release();',
  '    const bool was = btn_cmd_release();', 'lines', 'key_cmd_http'),
 ('5.4 a press for N ms is accepted during a hold (the timer would release)', 'main.c', '        if (s_btn_hold) why = "key held',
  '        if (0) why = "key held', 'lines', 'key_fail_hold'),
 ('5.5 /api/fpga/load without rule 5.3 for the hold', 'fpgaload.c', '    if (s_btn_hold) key_rule_check();', '', 'lines', 'key_http_hold'),
 ('5.5 hold=1 without checking RESET and IDCODE', 'main.c', ['        else if (hold && !gpio_get_level(PIN_RESET)) why = "instrument is off";\n',
  '        else if (hold && !key_id_ok()) why = "idcode";\n'], ['', ''], 'lines', 'key_http_hold'),
 ('R-14 "apply" without checking the length and CRC', 'upd_logic.c', '    if (len != U.len || crc != U.crc) return UPD_E_MISMATCH;\n    if (upd_port_fpga_busy()', '    if (upd_port_fpga_busy()', 'upd', ''),
 # M1-B: network S1–S8 (net_logic.c — test test_net_logic.c, kind 'net'; execution in main.c — lines test net_*)
 ('R-32 access point also when a network that was there since power-on is lost', 'net_logic.c',
  '    return !st->home_seen && in->now_us - st->epoch_us >= NET_US(NET_AP_AFTER_S);', '    return in->now_us - st->epoch_us >= NET_US(NET_AP_AFTER_S);', 'net', ''),
 ('R-32 the same — on the real main.c', 'net_logic.c',
  '    return !st->home_seen && in->now_us - st->epoch_us >= NET_US(NET_AP_AFTER_S);', '    return in->now_us - st->epoch_us >= NET_US(NET_AP_AFTER_S);', 'lines', 'net_lost_wait'),
 ('S3 access point time 10 s instead of 30', 'net_logic.h', '#define NET_AP_AFTER_S   30', '#define NET_AP_AFTER_S   10', 'net', ''),
 ('S3 restart without network brought back (900 s)', 'main.c', '    if (act & NET_A_CONNECT) esp_wifi_connect();',
  '    if (act & NET_A_CONNECT) esp_wifi_connect();\n    if (!s_sta_connected && s_home_set && now - s_sta_lost_us > 900000000LL) esp_restart();', 'lines', 'netboot net_lost_wait'),
 ('S7 network change commands without the busy check', 'net_logic.c', '    if (!busy) return 1;', '    return 1;', 'net', ''),
 ('S7 the same — on the real main.c', 'net_logic.c', '    if (!busy) return 1;', '    return 1;', 'lines', 'net_busy'),
 ('S7 return from the temporary network during an operation', 'net_logic.c', '        if (in->busy) return 0;', '        if (0) return 0;', 'net', ''),
 ('S4 access point taken down with a client on it', 'net_logic.c', '        if (in->ap_on && in->ap_clients == 0 && !in->busy && !net_ap_needed(st, in)',
  '        if (in->ap_on && !in->busy && !net_ap_needed(st, in)', 'net', ''),
 # S6: access point settings in STA mode (as 0.13.11) — IDF does not accept them; without verification the access point would come up open (T-062)
 ('S6 access point settings in STA mode, without verification and rewrite (0.13.11)', 'main.c',
  ['    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));\n    s_ap_ok = esp_wifi_set_config(WIFI_IF_AP, &s_ap_cfg) == ESP_OK && ap_cfg_check();',
   '        if (esp_wifi_set_config(WIFI_IF_AP, &s_ap_cfg) != ESP_OK || !ap_cfg_check()) {'],
  ['    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));\n    esp_wifi_set_config(WIFI_IF_AP, &s_ap_cfg); s_ap_ok = true;',
   '        if (0) {'], 'lines', 'net_boot_ap'),
 ('S6 access point settings in STA mode, with verification (access point does not come up)', 'main.c',
  '    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));\n    s_ap_ok =', '    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));\n    s_ap_ok =', 'lines', 'net_boot_ap'),
 ('S5 temporary network saved to NVS', 'main.c', '        strlcpy(s_tmp_ssid, ssid, sizeof(s_tmp_ssid));',
  '        nvs_set_home(ssid, pw);\n        strlcpy(s_tmp_ssid, ssid, sizeof(s_tmp_ssid));', 'lines', 'net_temp'),
 ('S3 temporary network counted as home (home_seen)', 'net_logic.c', '    if (!st->temp) st->home_seen = 1;', '    st->home_seen = 1;', 'net', ''),
 ('spec 2.16 §6.2 install flag clears by itself (300 s limit in the supervision step)', 'net_logic.c', '    const int64_t now = in->now_us;\n    int out = 0;\n',
  '    const int64_t now = in->now_us;\n    int out = 0;\n    static int64_t i0; if (!st->install) i0 = 0; else if (!i0) i0 = now; else if (now - i0 > NET_US(300)) st->install = 0;\n', 'net', ''),
 ('spec 2.16 §6.2 install flag clears by itself after 5 minutes (main.c)', 'main.c', '    const unsigned b = net_busy(&s_net, upd, s_fl_busy);',
  '    static int64_t i0; if (!s_net.install) i0 = 0; else if (!i0) i0 = esp_timer_get_time(); else if (esp_timer_get_time() - i0 > 300000000LL) s_net.install = 0;\n    const unsigned b = net_busy(&s_net, upd, s_fl_busy);', 'lines', 'net_busy'),
 ('spec 2.16 §6.2 install flag survives an ESP module restart', 'net_logic.c', '    *st = (struct net_state){0};', '    int k = st->install; *st = (struct net_state){0}; st->install = k;', 'net', ''),
 ('DSC1 flag 6 without the install flag', 'cfg_logic.c', '    if (n.busy || cfg_port_update_busy()', '    if (cfg_port_update_busy()', 'lines', 'net_busy'),
 ('No. 62 network change on probation (busy without an update)', 'main.c', '    const bool upd = cfg_port_update_busy() || st == UPD_PROBE_RX;',
  '    const bool upd = st == UPD_PROBE_RX;', 'lines', 'net_busy'),
 ('No. 64 second network not erased', 'main.c', '    if (!have || !flash_wr_take()) return;', '    if (1) return;', 'lines', 'net_legacy'),
 # M1-S return 1 (pins review of 0.15.0)
 ('S-1 /api/fpga/status reads JTAG without the flag (as 0.15.0)', 'fpgaload.c',
  '    if (!fl_busy_take()) return jtag_busy_reply(req) ? ESP_OK : fl_reply(req, "busy");\n    s_fl_st_after = fl_read32(0x41);\n    fl_busy_give();\n',
  '    s_fl_st_after = fl_read32(0x41);\n', 'lines', 'jtag_flag'),
 ('S-2 HTTP load with a key "for N ms"', 'fpgaload.c', '    if (key_ms_pressed()) {', '    if (0) {', 'lines', 'key_ms_load key_ms_load_fail'),
 ('S-2 C4 LOAD with a key "for N ms"', 'fpgaspi.c', '        else if (key_ms_pressed()) { fl_busy_give(); s_fs.result = FS_E_BUSY; }',
  '        else if (0) { fl_busy_give(); s_fs.result = FS_E_BUSY; }', 'lines', 'key_ms_load'),
 ('S-2 key_ms_pressed also sees the hold (a load during a hold is rejected)', 'main.c', '    return s_btn_until_us != 0 && !s_btn_hold;',
  '    return s_btn_until_us != 0;', 'lines', 'key_reload key_http_hold'),
 ('M-3 rule 5.3 without the RESET edge snapshot', 'main.c', '    if (s_ln_rst_edges != edges0 || s_ln_jtag_off != off0) { on = 0; s_key_rule_torn++; }',
  '    (void)edges0; (void)off0;', 'lines', 'key_rule_torn'),
]
def run(kind, d, sc):
    if kind == 'net':
        out = tempfile.mkdtemp()
        fl = '-std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -I' + d
        c = subprocess.run('gcc %s -o %s/n %s/test/test_net_logic.c %s/net_logic.c && %s/n' % (fl, out, ESP, d, out),
                           shell=True, capture_output=True, text=True)
        lines = c.stdout.strip().splitlines()
        return c.returncode != 0, (lines[-1] if lines else c.stderr[-300:])
    if kind == 'lines':
        r = subprocess.run([ESP + '/test/lines/run.sh', '--main', d] + sc.split(), capture_output=True, text=True)
        return r.returncode != 0, r.stdout.strip().splitlines()[-1] if r.stdout else r.stderr[-300:]   # test_lines exits 1 on any failure
    if kind == 'key':
        out = tempfile.mkdtemp()
        fl = '-std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -I' + d
        c = subprocess.run('gcc %s -o %s/k %s/test/test_key_logic.c %s/key_logic.c && %s/k' % (fl, out, ESP, d, out),
                           shell=True, capture_output=True, text=True)
        lines = c.stdout.strip().splitlines()
        return c.returncode != 0, (lines[-1] if lines else c.stderr[-300:])
    out = tempfile.mkdtemp()
    fl = '-std=gnu11 -O1 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -I' + d
    c = subprocess.run('gcc %s -o %s/u %s/test/test_upd.c %s/upd_logic.c %s/cfg_logic.c && %s/u' % (fl, out, ESP, d, d, out),
                       shell=True, capture_output=True, text=True)
    lines = c.stdout.strip().splitlines()
    return c.returncode != 0, (lines[-1] if lines else c.stderr[-300:])
ok = 0
for name, f, a, b, kind, sc in MUT:
    d = tempfile.mkdtemp()
    for x in os.listdir(ESP + '/main'):
        if x != 'secrets.h' and x.endswith(('.c', '.h')): shutil.copy(os.path.join(ESP, 'main', x), d)
    p = os.path.join(d, f); s = open(p).read()
    aa, bb = (a, b) if isinstance(a, list) else ([a], [b])   # M0.1-B: several edits in one file
    if any((x.search(s) is None) if isinstance(x, re.Pattern) else (x not in s) for x in aa): print('NO PLACE:', name); continue
    for x, y in zip(aa, bb): s = x.sub(y, s, 1) if isinstance(x, re.Pattern) else s.replace(x, y, 1)
    open(p, 'w').write(s)
    caught, last = run(kind, d, sc)
    ok += caught
    print('%-55s %s   [%s]' % (name, 'CAUGHT' if caught else 'NOT CAUGHT', last))
    shutil.rmtree(d)
print('caught %d of %d' % (ok, len(MUT)))
