// Greffon d'essai de l'extension « ui » (recomp/runtime/os/ui_mods.cpp) : une page « options » (ouverte depuis l'onglet
// Mods), un onglet à barre latérale, une fenêtre surgissante, des notifications, une question, un document et un
// catalogue de textes. Il écrit ce qui lui revient dans le journal (lignes « [mod] [probe_ui] ») et ne change pas le jeu.
//
//   gcc -std=c11 -O2 -Wall -Wextra -Werror -Wno-missing-field-initializers -shared -I recomp/runtime -o probe_ui.dll tools/plugin/probe_ui.c
// Installé dans mods/probe_ui/plugin/ ; mods/probe_ui/i18n/fr.json facultatif (« probe.title »: « Sonde ») ;
// lancé avec « recomp_main --mod probe_ui ». F1 : onglets Mods et Probe.
#include "plugin/sar_ui.h"

#include <stdio.h>
#include <string.h>

static const SarPluginApi *api;
static const SarUiApi *ui;

static int g_on = 1, g_mode = 0;
static double g_vol = 0.5;
static char g_name[33] = "Fox", g_pass[17] = "";
static int g_presses;

static void options(const SarUiBuilder *b, void *user) {
    (void)user;
    static const char *const modes[] = {"Off", "Casual", "Ranked"};
    if (b->opened) api->log("options opened");
    b->section(b, b->tr(b, "probe.section", "Settings"));
    if (b->row_toggle(b, "on", "Enabled", "Turns the probe on or off. This text is the row's tooltip.", &g_on))
        api->log("toggle -> %d", g_on), ui->setting_set(ui->ctx, "on", g_on ? "1" : "0");
    if (b->row_choice(b, "mode", "Mode", "A choice of three.", modes, 3, &g_mode)) api->log("mode -> %s", modes[g_mode]);
    if (b->row_range(b, "vol", "Volume", "A range from 0 to 1 by 0.05.", 0, 1, 0.05, "%.2f", &g_vol)) api->log("range -> %.2f", g_vol);
    if (b->row_text(b, "name", "Name", "your name", g_name, sizeof g_name, 0)) api->log("name -> '%s'", g_name);
    if (b->row_text(b, "pass", "Password", "secret", g_pass, sizeof g_pass, SAR_INPUT_PASSWORD)) api->log("password set (%zu chars)", strlen(g_pass));
    b->section(b, "Actions");
    if (b->row_action(b, "toast", "Show a toast", "F2", "A toast with a page: F2 (View) opens the popup.")) {
        SarUiToast t = {.size = sizeof t, .tone = SAR_UI_TONE_OK, .id = "hello", .title = "Probe", .text = "Pressed from the options page.", .seconds = 8, .page = "popup"};
        ui->toast(ui->ctx, &t);
    }
    if (b->row_action(b, "popup", "Open the popup", NULL, "SarUiApi.popup")) ui->popup(ui->ctx, "popup");
    static int asking;
    if (b->button(b, "reset", "Reset everything", SAR_UI_BUTTON_DANGER)) api->log("reset pressed"), asking = 1;
    if (asking) {   // the builder's question: asked each build until it has an answer
        static const char *const ans[] = {"Reset"};
        int r = b->ask(b, "confirm", "Reset?", "This is the builder's question.", ans, 1, SAR_UI_BUTTON_DANGER);
        if (r) api->log("builder ask -> %d", r), asking = 0;
    }
    char t[64];
    snprintf(t, sizeof t, "%d presses", g_presses);
    if (b->button(b, "press", "Press me", SAR_UI_BUTTON_PRIMARY)) g_presses++, api->log("press %d", g_presses);
    b->progress(b, "Progress", (float)g_vol, NULL, 0);
    b->progress(b, "Waiting", 0.0f / 0.0f, "…", 0);
    b->text(b, SAR_UI_TONE_DIM, t);
}

static void sidebar_general(const SarUiBuilder *b, void *user) {
    (void)user;
    b->heading(b, "Lobbies");
    b->list_begin(b, "lobbies", "No lobby.");
    static const char *const acts[] = {"Join", "Info"};
    for (int i = 0; i < 3; i++) {
        char id[16], title[32];
        snprintf(id, sizeof id, "lobby%d", i);
        snprintf(title, sizeof title, "Lobby %d", i + 1);
        SarUiListItem it = {.size = sizeof it, .id = id, .title = title, .detail = i == 1 ? "2/4" : "1/4", .badge = i == 0 ? 3 : 0, .subtitle = i == 2 ? "Corneria" : NULL, .tone = i == 2 ? SAR_UI_TONE_WARN : 0, .actions = acts, .n_actions = 2};
        int r = b->list_item2(b, &it);
        if (r) api->log("list item %s -> %d", id, r);
    }
    b->list_end(b);
    if (b->card(b, "card", "A card", "Cards show a title and text and can be activated.", NULL, SAR_UI_TONE_INFO)) api->log("card");
}
static void sidebar_about(const SarUiBuilder *b, void *user) {
    (void)user;
    b->document(b, "readme");
    if (b->row_action(b, "url", "Open the website", "https", "open_url")) ui->open_url(ui->ctx, "https://example.com");
    if (b->row_action(b, "clip", "Copy a code", NULL, "clipboard_set")) ui->clipboard_set(ui->ctx, "PROBE-1234");
}
static void popup(const SarUiBuilder *b, void *user) {
    (void)user;
    b->text(b, 0, "A popup page: over the game, the game waits.");
    if (b->button(b, "close", "Close", SAR_UI_BUTTON_PRIMARY)) ui->popup(ui->ctx, NULL);
}

static void answered(void *user, const char *id, int32_t a) {
    (void)user;
    api->log("ask '%s' answered %d", id, a);
}

static void on_close(void *user) {
    (void)user;
    api->log("ui closed");
}

static int setup(void) {
    if (!ui) return 0;
    api->log("ui table: version %u host %u, mod %s, language %s, port %s", ui->version, ui->host, ui->mod_name, ui->language, ui->port_version);
    SarUiPage p = {.size = sizeof p, .layout = SAR_UI_LAYOUT_CONTENT, .id = "options", .title = "Probe options", .build = options};
    api->log("page options: %d", ui->page(ui->ctx, &p));
    SarUiPage s = {.size = sizeof s, .layout = SAR_UI_LAYOUT_SIDEBAR_CONTENT, .id = "main", .title = "Probe", .title_key = "probe.title", .start_entry = "about"};
    api->log("page main: %d", ui->page(ui->ctx, &s));
    SarUiNavItem n1 = {.size = sizeof n1, .page = "main", .id = "general", .label = "General", .badge = 2, .build = sidebar_general};
    SarUiNavItem n2 = {.size = sizeof n2, .page = "main", .id = "about", .label = "About", .order = 1, .build = sidebar_about};
    api->log("nav: %d %d", ui->nav_item(ui->ctx, &n1), ui->nav_item(ui->ctx, &n2));
    SarUiPage pp = {.size = sizeof pp, .layout = SAR_UI_LAYOUT_CONTENT, .id = "popup", .title = "Probe popup", .build = popup, .present = SAR_UI_PRESENT_POPUP, .subtitle = "subtitle"};
    api->log("page popup: %d", ui->page(ui->ctx, &pp));
    SarUiTab t = {.size = sizeof t, .where = SAR_UI_TAB_OVERLAY, .id = "probe", .title = "Probe", .badge = 1, .page = "main", .title_key = "probe.title"};
    api->log("tab: %d", ui->tab(ui->ctx, &t));
    static const char doc[] = "# Probe\nA **document** set with document_set.\n\n- a bullet\n- [a link](https://example.com)\n\nThe end.";
    api->log("document: %d", ui->document_set(ui->ctx, "readme", doc, sizeof doc - 1));
    SarUiToast to = {.size = sizeof to, .tone = SAR_UI_TONE_INFO, .id = "start", .title = "Probe loaded", .text = "Open the menu (F1) for its tab.", .seconds = 10};
    api->log("toast: %d", ui->toast(ui->ctx, &to));
    static const char *const ans[] = {"Yes", "No"};
    SarUiAsk q = {.size = sizeof q, .style = SAR_UI_BUTTON_PRIMARY, .id = "hello", .title = "Probe question", .text = "Asked with SarUiApi.ask at start.", .answers = ans, .n_answers = 2, .answer = answered};
    api->log("ask: %d", ui->ask(ui->ctx, &q));
    ui->on_close(ui->ctx, on_close, NULL);
    char v[8];
    if (ui->setting_get(ui->ctx, "on", v, sizeof v)) g_on = v[0] == '1';
    char dir[512];
    if (ui->data_dir(ui->ctx, dir, sizeof dir)) api->log("data_dir %s", dir);
    api->log("text: %s", ui->text(ui->ctx, "probe.title", "(no catalog)"));
    return 1;
}

SAR_PLUGIN_EXPORT int sar_plugin_init(const SarPluginApi *a, uint32_t version, const char **message) {
    (void)version, (void)message;
    api = a;
    ui = sar_ui_get(a);
    api->log("sar_ui_get: %s", ui ? "table" : "NULL");
    setup();
    return 0;
}

SAR_PLUGIN_EXPORT int sar_ui_init(const SarUiApi *u, uint32_t v, const char **message) {
    (void)message;
    api->log("sar_ui_init: version %u, same table: %s", v, u == ui ? "yes" : "no");
    return 0;
}
