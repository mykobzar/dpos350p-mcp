/* Screens of the app "Service".  See service_ui.h. */
#include "service_ui.h"

enum { X0 = 4, XR = 1018, BY = 68, KY = 536, KH = 60, ROW_H = 60, ROW_P = 64, LW = 728, PX = 736, PW = 282, CHIP_W = 160, VX = 236 };

static void add(struct sv_btn *b, int *n, int id, int x, int y, int w, int h, const char *label)
{
    struct sv_btn *p = &b[(*n)++];
    p->id = (uint8_t)id; p->off = 0; p->x = (int16_t)x; p->y = (int16_t)y; p->w = (int16_t)w; p->h = (int16_t)h; p->label = label;
}

int sv_buttons(const sv_state *s, struct sv_btn *b)
{
    static const char *const key[PG_N] = {"Device info", "Check all", "Screen test", "Backup", "Calibration", "Recovery", "Exit"};
    int i, n = 0, run = 0, lock = (s->page == PG_BACKUP && s->step == BK_SAVE) || (s->page == PG_CAL && (s->step == CL_WRITE || s->step == CL_SAVE));
    if (s->page == PG_TEST && (s->step == TS_COLOUR || s->step == TS_TOUCH)) return 0;     /* the whole screen is the test */
    if (s->page == PG_RECOVERY && s->step == RC_ENTER) lock = 1;
    int k = 0, keys = PG_N - (SV_LEVEL < 4) - (SV_LEVEL < 2), pitch = XR / keys & ~3;       /* 7 keys: 144, 6: 168, 5: 200 */
    for (i = 0; i < PG_N; i++)
        if ((i != PG_RECOVERY || SV_LEVEL >= 4) && (i != PG_TEST || SV_LEVEL >= 2))     /* the keys of this version share the full width */
            add(b, &n, SVB_KEY0 + i, X0 + pitch * k, KY, k < keys - 1 ? pitch - 4 : XR - X0 - pitch * k, KH, key[i]), k++;
    switch (s->page) {
    case PG_CHECK:
        for (i = 0; i < SV_ROWS; i++) run |= s->check[i].rs == RS_RUN;
        run |= s->checks_done > 0 && s->checks_done < SV_ROWS;
        add(b, &n, SVB_START, PX, BY + 320, PW, 124, run ? "Stop" : s->checks_done == SV_ROWS ? "Repeat" : "Start");
        break;
    case PG_BACKUP:
        if (s->step == BK_HOME) { add(b, &n, SVB_SAVE_DEV, X0, BY + 64, 504, 124, "Save to device"); add(b, &n, SVB_COPY_PC, 512, BY + 64, 506, 124, "Copy to PC"); }
        break;
    case PG_CAL:
        if (s->step == CL_HOME) {
            add(b, &n, SVB_CAL_SAVE, X0, BY + 64, SV_LEVEL >= 3 ? 504 : XR - X0, 124, "Save");
            if (SV_LEVEL >= 3) { add(b, &n, SVB_CAL_RESTORE, 512, BY + 64, 506, 124, "Restore"); b[n - 1].off = !s->can_restore; }
        }
        if (s->step == CL_LIST) {
            for (i = 0; i < s->nfiles && i < SV_FILES; i++) { add(b, &n, SVB_FILE0 + i, X0, BY + ROW_P * (i + 1), LW, ROW_H, 0); b[n - 1].off = !s->file[i].usable; }
            add(b, &n, SVB_NEXT, PX, BY, PW, 124, "Next"); b[n - 1].off = s->sel >= s->nfiles || s->sel >= SV_FILES || !s->file[s->sel].usable;
            add(b, &n, SVB_CANCEL, PX, BY + 384, PW, 60, "Cancel");
        }
        if (s->step == CL_ASK || s->step == CL_HOLD) { add(b, &n, SVB_HOLD_RESTORE, X0, BY + 192, XR - X0, 124, "Hold to restore"); b[n - 1].off = s->batt > 100; add(b, &n, SVB_CANCEL, X0, BY + 384, XR - X0, 60, "Cancel"); }
        if (s->step == CL_DONE) add(b, &n, SVB_RESTART, X0, BY + 128, XR - X0, 124, "Restart");
        if (s->step == CL_FAIL) add(b, &n, SVB_AGAIN, X0, BY + 128, XR - X0, 124, "Try again");
        break;
    case PG_RECOVERY:
        if (s->step == RC_WARN || s->step == RC_HOLD) { add(b, &n, SVB_HOLD_RECOVERY, X0, BY + 320, XR - X0, 124, "Hold to enter recovery mode"); b[n - 1].off = s->batt > 100 || s->chip_class == CHIP_CHECKING; }
        break;
    case PG_TEST:
        if (s->step == TS_INTRO) { add(b, &n, SVB_TEST_SCREEN, X0, BY + 128, 504, 124, "Test screen"); add(b, &n, SVB_TEST_TOUCH, 512, BY + 128, 506, 124, "Test touch"); }
        if (s->step == TS_DONE) { add(b, &n, SVB_REPEAT, PX, BY + 320, PW, 60, "Repeat"); add(b, &n, SVB_DONE, PX, BY + 384, PW, 60, "Done"); }
        break;
    default:
        break;
    }
    if (lock) for (i = 0; i < n; i++) b[i].off = 1;
    if (s->stuck) for (i = 0; i < n; i++) b[i].off = b[i].id != SVB_KEY0 + PG_EXIT;
    return n;
}

/* the buttons of the list; the open page has the filled key, a held button is lit at once */
static void buttons(fn_ctx *c, const sv_state *s)
{
    struct sv_btn b[SV_BTN_MAX]; int i, n = sv_buttons(s, b);
    int held = s->page == PG_CAL && s->step == CL_HOLD ? SVB_HOLD_RESTORE : s->page == PG_RECOVERY && s->step == RC_HOLD ? SVB_HOLD_RECOVERY : SVB_NONE;
    for (i = 0; i < n; i++)
        if (b[i].label) fn_button(c, b[i].x, b[i].y, b[i].w, b[i].h, b[i].label,
                  b[i].off ? FN_ST_OFF : b[i].id == s->press || b[i].id == held ? FN_ST_PRESS : b[i].id == SVB_KEY0 + s->page ? FN_ST_SEL : FN_ST_NORMAL, FN_BG, 0);
}

/* shown over the screen name while the empty-battery countdown runs */
static void warn_empty(fn_ctx *c, const sv_state *s)
{
    if (s->empty) fn_chip(c, X0, 4, LW, 60, "Battery empty: the device will switch off. Charge it.", FN_CHIP_ERROR, 0);
}

static void frame(fn_ctx *c, const sv_state *s, const char *title)
{
    fn_numval n;
    fn_tile(c, X0, 4, LW, 60, FN_ZONE1);
    fn_label(c, fn_tx(c), X0 + 12, 4, 60, title, FN_TEXT, FN_ZONE1, FN_LEFT, 0);
    if (s->batt > 100) fn_fmt_dashes(&n, 3, 3); else fn_fmt_fixed(&n, s->batt, 3, 0, 1);   /* 255: not measured yet */
    n.unit = "%";
    fn_mtile(c, PX, 4, 176, 60, FN_ROLE_AUTO, "Battery", &n, fn_text_width(fn_tx(c), "%"), 0);
    fn_chip(c, 916, 4, XR - 916, 60, "USB", s->usb ? FN_CHIP_OK : FN_CHIP_OFF, 0);
}

static void result(fn_ctx *c, int y, uint8_t rs)
{
    static const char *const w[] = {"\xE2\x80\x92", "Checking", "OK", "FAIL", "Not installed"};
    static const uint8_t k[] = {FN_CHIP_OFF, FN_CHIP_SEL, FN_CHIP_OK, FN_CHIP_ERROR, FN_CHIP_INFO};
    fn_chip(c, X0 + LW - CHIP_W, y, CHIP_W, ROW_H, w[rs], (fn_chip_kind)k[rs], 0);
}

/* one message to the user on a tile: what to do, one or two short sentences */
static void message(fn_ctx *c, int x, int y, int w, int h, const char *text)
{
    fn_tile(c, x, y, w, h, FN_ZONE1);
    fn_para(c, fn_tx(c), x + 12, y + 20, w - 24, text, FN_TEXT, FN_ZONE1, 6, 32);
}

static void page_info(fn_ctx *c, const sv_state *s)
{
    int i, y;
    frame(c, s, "Device info");
    for (i = 0; i < SV_ROWS; i++) {
        y = BY + ROW_P * i;
        fn_tile(c, X0, y, XR - X0, ROW_H, FN_ZONE1);
        fn_label(c, fn_tx(c), X0 + 12, y, ROW_H, s->info[i].label, FN_TEXT2, FN_ZONE1, FN_LEFT, 0);
        fn_label(c, fn_tx(c), VX, y, ROW_H, s->info[i].value, FN_TEXT, FN_ZONE1, FN_LEFT, 0);
    }
}

static void page_check(fn_ctx *c, const sv_state *s)
{
    fn_numval n; int i, y, fail = 0, run = s->checks_done > 0 && s->checks_done < SV_ROWS, done = s->checks_done == SV_ROWS;
    for (i = 0; i < SV_ROWS; i++) { fail += s->check[i].rs == RS_FAIL; run |= s->check[i].rs == RS_RUN; }
    frame(c, s, "Check all");
    for (i = 0; i < SV_ROWS; i++) {
        y = BY + ROW_P * i;
        fn_tile(c, X0, y, LW - CHIP_W - 4, ROW_H, FN_ZONE1);
        fn_label(c, fn_tx(c), X0 + 12, y, ROW_H, s->check[i].label, FN_TEXT2, FN_ZONE1, FN_LEFT, 0);
        if (s->check[i].value) fn_label(c, fn_tx(c), VX, y, ROW_H, s->check[i].value, FN_TEXT, FN_ZONE1, FN_LEFT, 0);
        result(c, y, s->check[i].rs);
    }
    fn_chip(c, PX, BY, PW, 60, run ? "Checking" : !done ? "Ready" : fail ? "Problem found" : "No problems", run ? FN_CHIP_SEL : !done ? FN_CHIP_QUIET : fail ? FN_CHIP_ERROR : FN_CHIP_OK, 0);
    fn_tile(c, PX, BY + 64, PW, 60, FN_ZONE1);
    if (run || done) fn_fmt_fixed(&n, s->checks_done, 1, 0, 1); else fn_fmt_dashes(&n, 1, 1);
    n.unit = "of 7"; fn_counter(c, PX, BY + 64, PW, 60, "Done", &n, "of 7");
}

static void line(fn_ctx *c, int y, const char *label, const char *value)
{
    fn_tile(c, X0, y, XR - X0, ROW_H, FN_ZONE1);
    fn_label(c, fn_tx(c), X0 + 12, y, ROW_H, label, FN_TEXT2, FN_ZONE1, FN_LEFT, 0);
    fn_label(c, fn_tx(c), VX, y, ROW_H, value, FN_TEXT, FN_ZONE1, FN_LEFT, 0);
}

static void progress(fn_ctx *c, int y, const char *label, int kb, int total)
{
    fn_numval n;
    fn_tile(c, X0, y, XR - X0, 124, FN_ZONE1);
    fn_label(c, fn_tx(c), X0 + 12, y, 60, label, FN_TEXT2, FN_ZONE1, FN_LEFT, 0);
    fn_fmt_fixed(&n, kb, 5, 0, 1); n.unit = "KB";
    fn_big(c, fn_n2(c), XR - 12, y + 12, &n, "KB", FN_TEXT, FN_TEXT2, FN_ZONE1, 0);
    fn_bar(c, X0 + 12, y + 92, 988, kb, total, FN_ZONE1, FN_ACCENT);
}

static void page_backup(fn_ctx *c, const sv_state *s)
{
    static const char *const st[] = {0, "Saving", "Backup saved", "Not enough space", "Waiting for PC", "Copying", "Backup complete", "Backup has errors", "Battery low",
        "Already saved", "Backup has errors", "Backup failed", "USB disconnected"};
    static const uint8_t k[] = {0, FN_CHIP_SEL, FN_CHIP_OK, FN_CHIP_ERROR, FN_CHIP_INFO, FN_CHIP_SEL, FN_CHIP_OK, FN_CHIP_WARN, FN_CHIP_ERROR,
        FN_CHIP_INFO, FN_CHIP_WARN, FN_CHIP_ERROR, FN_CHIP_WARN};
    static const char *const msg[] = {0,
        "Do not switch the device off.",
        "Copy the file to your PC: Standard \xE2\x80\xBA System \xE2\x80\xBA USB connect \xE2\x80\xBA " "BACKUP",
        "Delete files on the internal disk and try again.",
        "Connect USB and start the backup program on the PC.",
        "Do not disconnect USB.",
        "The backup is saved on the PC. Use it only for this device.",
        "Some data could not be read correctly. Repeat the backup.",
        "Charge the battery to 20 % or more.",
        "The flash has not changed since the last backup.",
        "Some data could not be read correctly. Repeat the backup.",
        0,
        "Connect USB and start the backup program again."};
    static const char *const why[] = {0,
        "The internal disk could not be used. Check it on a PC.",
        "The file could not be saved correctly. Try again.",
        "Too many backups. Copy them to your PC and delete them.",
        "The flash chip does not answer. Switch the device off and on.",
        "Delete files on the internal disk and try again.",
        "This flash chip has no calibration area.",
        "The flash could not be read reliably. Try again."};
    frame(c, s, "Backup");
    if (s->step == BK_HOME) {
        message(c, X0, BY, XR - X0, 60, "Copy of the firmware, settings and calibration.");
        line(c, BY + 192, "Last backup", s->last_full); line(c, BY + 256, "Free space", s->free_space);
        return;
    }
    fn_chip(c, X0, BY, XR - X0, 60, st[s->step], (fn_chip_kind)k[s->step], 0);
    message(c, X0, BY + 64, XR - X0, 60, s->step == BK_FAILED ? why[s->err] : msg[s->step]);
    if (s->step == BK_SAVED || s->step == BK_SAME || s->step == BK_SAVED_BAD) line(c, BY + 128, "File", s->last_full);
    if (s->step == BK_SAVE || (s->step >= BK_COPY && s->step <= BK_WARN))
        progress(c, BY + 128, s->step != BK_SAVE && s->step != BK_COPY ? "Size" :
                 s->pass == 2 ? "Verifying" : s->pass == 3 ? "Saving" : s->pass == 4 ? "Checking file" : "Copying", s->copied_kb, s->total_kb);
}

static void page_cal(fn_ctx *c, const sv_state *s)
{
    static const char *const st[] = {0, "Calibration saved", "Already saved", 0, 0, 0, "Restoring", "Calibration restored", "Restore failed", "Restore is not available", "Battery low",
        "Saving", "Calibration not saved", "Calibration not restored"};
    static const char *const ph[] = {"Restoring", "Checking the backup", "Saving the current calibration"};
    static const uint8_t k[] = {0, FN_CHIP_OK, FN_CHIP_INFO, 0, 0, 0, FN_CHIP_SEL, FN_CHIP_OK, FN_CHIP_ERROR, FN_CHIP_WARN, FN_CHIP_ERROR,
        FN_CHIP_SEL, FN_CHIP_ERROR, FN_CHIP_ERROR};
    static const char *const msg[] = {0,
        "Copy the file to your PC: Standard \xE2\x80\xBA System \xE2\x80\xBA USB connect \xE2\x80\xBA " "BACKUP",
        "The calibration has not changed since the last backup.", 0, 0, 0,
        "Do not switch the device off.",
        "Restart the device to use the restored calibration.",
        "Do not switch the device off. Try again.",
        "This flash chip is not supported.",
        "Charge the battery to 40 % or more.",
        "Do not switch the device off.", 0, 0};
    static const char *const why[] = {0,
        "The internal disk could not be used. Check it on a PC.",
        "The file could not be saved correctly. Try again.",
        "Too many backups. Copy them to your PC and delete them.",
        "The flash chip does not answer. Switch the device off and on.",
        "Delete files on the internal disk and try again.",
        "This flash chip has no calibration area.",
        "The flash could not be read reliably. Try again.",
        "This backup cannot be used. Select another one.",
        "This device has no serial number."};
    const char *text = msg[s->step];
    int i, y, lit = s->press >= SVB_FILE0 && s->press < SVB_FILE0 + SV_FILES ? s->press - SVB_FILE0 : s->sel;
    frame(c, s, "Calibration");
    if (s->step == CL_HOME) {
        message(c, X0, BY, XR - X0, 60, SV_LEVEL >= 3 ? "Save the calibration, or restore it from a backup." : "Save a copy of the calibration to the internal disk.");
        line(c, BY + 192, "Last backup", s->last_cal);
        return;
    }
    if (s->step == CL_LIST) {
        message(c, X0, BY, LW, 60, "Select a backup.");
        for (i = 0; i < s->nfiles && i < SV_FILES; i++) {
            fn_role bg = i == lit ? FN_SEL : FN_ZONE1, fg = i == lit ? FN_ON_SEL : s->file[i].usable ? FN_TEXT : FN_TEXT_OFF;
            y = BY + ROW_P * (i + 1); fn_tile(c, X0, y, LW, ROW_H, bg);
            fn_label(c, fn_tx(c), X0 + 12, y, ROW_H, s->file[i].name, fg, bg, FN_LEFT, 0);
            if (s->file[i].note) fn_label(c, fn_tx(c), X0 + LW - 12, y, ROW_H, s->file[i].note, fg, bg, FN_RIGHT, 0);
        }
        return;
    }
    if (s->step == CL_ASK || s->step == CL_HOLD) {
        line(c, BY, "Restore from", s->file[s->sel].name);
        message(c, X0, BY + 64, XR - X0, 60, "The current calibration will be saved first and then replaced.");
        if (s->step == CL_HOLD) { fn_tile(c, X0, BY + 164, XR - X0, 24, FN_ZONE1); fn_bar(c, X0 + 12, BY + 172, 988, s->hold, 100, FN_ZONE1, FN_ACCENT); }
        if (s->file[s->sel].other_fw) fn_chip(c, X0, BY + 320, XR - X0, 60, "This backup may not match the installed firmware", FN_CHIP_WARN, 0);
        return;
    }
    if (s->step == CL_ERROR || s->step == CL_NOTDONE || (s->step == CL_NOCHIP && s->err == SVE_SERIAL)) text = why[s->err];
    if (s->step == CL_FAIL && !s->changed) text = "The calibration has not changed. Try again.";
    fn_chip(c, X0, BY, XR - X0, 60, s->step == CL_WRITE ? ph[s->phase] : st[s->step], (fn_chip_kind)k[s->step], 0);
    message(c, X0, BY + 64, XR - X0, 60, text);
    if (s->step == CL_SAVED || s->step == CL_SAME) line(c, BY + 128, "File", s->last_cal);
    if (s->step == CL_WRITE && s->phase == WR_WRITE) progress(c, BY + 128, "Restoring", s->copied_kb, s->total_kb);
}

static void page_test(fn_ctx *c, const sv_state *s)
{
    fn_numval n; int r, q, hit = 0;
    if (s->step == TS_COLOUR) { fn_fill565(c, 0, 0, 1022, 600, s->colour); return; }
    if (s->step == TS_TOUCH) {
        for (r = 0; r < SV_LINES; r++) for (q = 0; q < SV_COLS; q++) fn_tile(c, 4 + 60 * q, 4 + 60 * r, q == SV_COLS - 1 ? 54 : 56, r == SV_LINES - 1 ? 52 : 56, s->touched[r][q] ? FN_SEL : FN_ZONE1);
        return;
    }
    for (r = 0; r < SV_LINES; r++) for (q = 0; q < SV_COLS; q++) hit += s->touched[r][q] != 0;
    frame(c, s, "Screen test");
    if (s->step == TS_INTRO) {
        message(c, X0, BY, 504, 124, "Look for bad pixels. Tap to change the colour.");
        message(c, 512, BY, 506, 124, "Draw over the whole screen with a finger.");
        return;
    }
    fn_chip(c, X0, BY, LW, 60, hit == SV_COLS * SV_LINES ? "Touch OK" : "No touch in the dark cells", hit == SV_COLS * SV_LINES ? FN_CHIP_OK : FN_CHIP_WARN, 0);
    fn_tile(c, X0, BY + 64, LW, 380, FN_ZONE1);                     /* small map of the field */
    for (r = 0; r < SV_LINES; r++) for (q = 0; q < SV_COLS; q++) fn_tile(c, 64 + 36 * q, BY + 76 + 36 * r, 32, 32, s->touched[r][q] ? FN_SEL : FN_ZONE2);
    fn_fmt_fixed(&n, hit, 3, 0, 1); n.unit = "of 170"; fn_counter(c, PX, BY, PW, 60, "Touched", &n, "of 170");
}

/* the flash chip may still sleep: a restart would lead into the recovery mode */
static const char unplug[] = "Unplug USB, switch the device off, wait 10 seconds and switch it on.";

static void page_recovery(fn_ctx *c, const sv_state *s)
{
    static const char *const w[] = {0, "Do not write with xfel: it erases the firmware", "Unknown flash chip: do not write to it", "Checking the flash chip"};
    static const uint8_t k[] = {FN_CHIP_INFO, FN_CHIP_ERROR, FN_CHIP_WARN, FN_CHIP_SEL};
    frame(c, s, "Recovery mode");
    if (s->step == RC_ENTER) {
        fn_chip(c, X0, BY, XR - X0, 60, "Recovery mode is starting", FN_CHIP_SEL, 0);
        message(c, X0, BY + 64, XR - X0, 60, "Connect USB and start the recovery program on the PC.");
        message(c, X0, BY + 128, XR - X0, 60, "To exit, use \"leave\" of that program, or unplug USB and switch the device off.");
        return;
    }
    if (s->step == RC_LOWBATT) {
        fn_chip(c, X0, BY, XR - X0, 60, "Battery low", FN_CHIP_ERROR, 0);
        message(c, X0, BY + 64, XR - X0, 60, "Charge the battery to 40 % or more.");
        return;
    }
    if (s->step == RC_FAILED || s->step == RC_UNPLUG) {
        fn_chip(c, X0, BY, XR - X0, 60, "Recovery mode did not start", FN_CHIP_ERROR, 0);
        message(c, X0, BY + 64, XR - X0, 60, s->step == RC_FAILED ? s->why : unplug);
        return;
    }
    message(c, X0, BY, XR - X0, 60, "The screen will go dark and the PC will control the device over USB.");
    message(c, X0, BY + 64, XR - X0, 60, "Make a backup first.");
    if (w[s->chip_class]) fn_chip(c, X0, BY + 128, XR - X0, 60, w[s->chip_class], (fn_chip_kind)k[s->chip_class], 0);
    message(c, X0, w[s->chip_class] ? BY + 192 : BY + 128, XR - X0, 60, "Disconnect the probes from the inputs and the generator.");
    if (s->step == RC_HOLD) { fn_tile(c, X0, BY + 292, XR - X0, 24, FN_ZONE1); fn_bar(c, X0 + 12, BY + 300, 988, s->hold, 100, FN_ZONE1, FN_ACCENT); }
}

static void page_exit(fn_ctx *c, const sv_state *s)
{
    frame(c, s, "Exit");
    if (s->step == EX_RESTART) { fn_chip(c, X0, BY, XR - X0, 60, "Restarting to the loader", FN_CHIP_SEL, 0); return; }
    if (s->step == EX_CAL) {
        fn_chip(c, X0, BY, XR - X0, 60, "The calibration is not complete", FN_CHIP_WARN, 0);
        message(c, X0, BY + 64, XR - X0, 60, "Open Calibration and restore it before you exit.");
        return;
    }
    fn_chip(c, X0, BY, XR - X0, 60, "Switch the device off to exit", FN_CHIP_WARN, 0);
    message(c, X0, BY + 64, XR - X0, 60, s->step == EX_UNPLUG ? unplug : "Hold the power button until the screen goes dark.");
}

void sv_screen(fn_ctx *c, void *state)
{
    const sv_state *s = state;
    static void (*const pg[PG_N])(fn_ctx *, const sv_state *) = {page_info, page_check, page_test, page_backup, page_cal, page_recovery, page_exit};
    pg[s->page](c, s);
    if (s->page == PG_TEST && (s->step == TS_COLOUR || s->step == TS_TOUCH)) {
        if (s->empty) warn_empty(c, s);
        return;
    }
    buttons(c, s);
    warn_empty(c, s);
}
