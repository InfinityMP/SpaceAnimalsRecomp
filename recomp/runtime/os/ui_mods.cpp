// L'extension « ui » des greffons dans le menu en jeu : voir ui_mods.h et plugin/sar_ui.h.
//
// Quatre parties :
//   1. le registre (pages, entrées, onglets, notifications, questions, documents) et la table SarUiApi par greffon ;
//   2. les catalogues de textes des mods (<dossier du mod>/i18n/<langue>.json) ;
//   3. le constructeur : un build ajoute des descripteurs, ce que le joueur a fait revient par id au build suivant ;
//   4. la pile des pages, la mise en page, le dessin et les entrées (allure du menu, menu_ui.h).
#include "ui_mods.h"

#include "menu.h"
#include "plugin/sar_ui.h"
#include "settings.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>

namespace hos {
namespace {

using Horloge = std::chrono::steady_clock;
constexpr int kMax = 16;   // greffons (plugin.cpp kGreffons)

// champ d'une structure du greffon présent : sa taille (premier champ) atteint sa fin
#define LU(p, T, f) ((p)->size >= offsetof(T, f) + sizeof((p)->f))

void journal(int g, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void journal(int g, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    plugin_journal_v(g, fmt, ap);
    va_end(ap);
}

// texte UTF-8 coupé à `max` octets sur un caractère entier
std::string couper(const char* t, size_t max) {
    if (!t) return "";
    size_t n = strnlen(t, max + 1);
    if (n <= max) return std::string(t, n);
    n = max;
    while (n && ((unsigned char)t[n] & 0xC0) == 0x80) n--;
    return std::string(t, n);
}
std::string ch(const char* t) { return couper(t, 1023); }

bool id_valide(const char* id) {
    if (!id || !*id) return false;
    size_t n = 0;
    for (const char* p = id; *p; p++, n++) {
        const char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("._-:/", c))) return false;
    }
    return n <= 63;
}

// textes du runtime (anglais, français) : les rares mots que l'interface des mods ajoute au menu
bool francais() {
    static const bool fr = language_code().compare(0, 2, "fr") == 0;
    return fr;
}
const char* T(const char* en, const char* fr) { return francais() ? fr : en; }

// ======================================================================== 1. registre
struct Icone {
    uint32_t genre = SAR_UI_ICON_NONE, texture = 0;
    std::string nom;
};
Icone icone_de(const SarUiIcon* i) {
    Icone r;
    if (!i) return r;
    r.genre = i->kind;
    r.texture = i->texture;
    r.nom = couper(i->name, 127);
    return r;
}

struct PageR {
    std::string id, titre, titre_cle, sous, sous_cle, depart;
    uint32_t disposition = SAR_UI_LAYOUT_CONTENT, drapeaux = 0, present = SAR_UI_PRESENT_PAGE;
    SarUiBuildFn build = nullptr;
    void* user = nullptr;
    Icone icone;
};
struct NavR {
    std::string page, id, label, label_cle;
    uint32_t drapeaux = 0;
    int badge = 0, ordre = 0;
    uint64_t seq = 0;
    SarUiBuildFn build = nullptr;
    void* user = nullptr;
};
struct OngletR {
    int g = -1;
    std::string id, titre, titre_cle, page;
    int badge = 0, ordre = 0;
    uint32_t drapeaux = 0;
    uint64_t seq = 0;
    SarUiBuildFn build = nullptr;
    void* user = nullptr;
};
struct NotifR {
    int g = -1;
    std::string id, titre, texte, page;
    uint32_t ton = 0;
    float secondes = 6;
    void (*activer)(void*) = nullptr;
    void* user = nullptr;
    bool montree = false;
    Horloge::time_point debut{};
};
struct QuestionR {
    int g = -1;
    std::string id, titre, texte;
    std::vector<std::string> reponses;
    uint32_t style = 0;
    void (*repondre)(void*, const char*, int32_t) = nullptr;
    void* user = nullptr;
};
struct Catalogue {
    bool lu = false;
    std::map<std::string, std::string> textes;
};
struct Greffe {
    bool ui = false;        // la table a été donnée
    bool ferme = false;     // on_close a eu lieu (fin du jeu, greffon refusé)
    std::map<std::string, PageR> pages;
    std::vector<NavR> navs;
    std::map<std::string, std::string> documents;
    std::map<std::string, Catalogue> catalogues;   // par langue
    size_t octets_catalogues = 0;
    void (*a_la_fermeture)(void*) = nullptr;
    void* fermeture_user = nullptr;
    void (*en_faute)(void*) = nullptr;
    void* faute_user = nullptr;
    std::string port, dossier, mod, langue;
    SarUiApi api{};
};

std::mutex g_mx;
std::mutex g_cat_mx;   // catalogues (texte_de) : pris sous g_mx parfois, jamais l'inverse
Greffe g_gr[kMax];
std::map<std::pair<int, std::string>, OngletR> g_onglets;   // (greffon, id)
std::deque<NotifR> g_notifs;
std::deque<QuestionR> g_questions;
std::vector<std::pair<int, std::string>> g_ouvertures;     // open() : (greffon, page ; vide : retour)
std::vector<std::pair<int, std::string>> g_surgissantes;   // popup() : (greffon, page ; vide : fermer)
uint64_t g_seq = 0;
std::atomic<bool> g_change{false};

int greffon_de(void* ctx) {
    const intptr_t g = (intptr_t)ctx - 1;
    return g >= 0 && g < kMax && g < plugin_nombre() && plugin_actif((int)g) && g_gr[g].ui && !g_gr[g].ferme ? (int)g : -1;
}

// ---- les entrées de SarUiApi
void ui_log(void* ctx, const char* fmt, ...) {
    const intptr_t g = (intptr_t)ctx - 1;
    va_list ap;
    va_start(ap, fmt);
    plugin_journal_v((int)g, fmt, ap);
    va_end(ap);
}
int ui_setting_get(void* ctx, const char* k, char* out, size_t cap) {
    const int g = (int)((intptr_t)ctx - 1);
    return plugin_reglage_lire(g, k, out, cap);
}
int ui_setting_set(void* ctx, const char* k, const char* v) {
    const int g = (int)((intptr_t)ctx - 1);
    return plugin_reglage_ecrire(g, k, v);
}
const char* ui_i18n(void*, const char* key) {
    if (!key) return nullptr;
    static const struct {
        const char *k, *en, *fr;
    } kTextes[] = {{"back", "Back", "Retour"}, {"ok", "OK", "OK"},         {"cancel", "Cancel", "Annuler"},
                   {"yes", "Yes", "Oui"},       {"no", "No", "Non"},       {"close", "Close", "Fermer"},
                   {"options", "Options", "Options"}, {"mods", "Mods", "Mods"}, {"loading", "Loading…", "Chargement…"}};
    for (auto& t : kTextes)
        if (!strcmp(t.k, key)) return T(t.en, t.fr);
    return nullptr;
}

int ui_page(void* ctx, const SarUiPage* p) {
    const int g = greffon_de(ctx);
    if (g < 0 || !p || !LU(p, SarUiPage, flags)) return 0;
    if (!id_valide(p->id) || !strncmp(p->id, "core:", 5)) {
        journal(g, "ui: page refused: id '%s' (1 to 63 of letters, digits, . _ - : /, not core:)", p->id ? p->id : "(null)");
        return 0;
    }
    if (p->layout != SAR_UI_LAYOUT_CONTENT && p->layout != SAR_UI_LAYOUT_SIDEBAR_CONTENT) {
        journal(g, "ui: page '%s' refused: layout %u", p->id, p->layout);
        return 0;
    }
    PageR r;
    r.id = p->id;
    r.titre = couper(p->title, 127);
    r.disposition = p->layout;
    r.build = p->build;
    r.user = p->user;
    r.drapeaux = p->flags;
    if (LU(p, SarUiPage, title_key) && p->title_key) r.titre_cle = couper(p->title_key, 63);
    if (LU(p, SarUiPage, present)) {
        if (p->present > SAR_UI_PRESENT_POPUP) {
            journal(g, "ui: page '%s' refused: present %u", p->id, p->present);
            return 0;
        }
        r.present = p->present;
    }
    if (LU(p, SarUiPage, icon)) r.icone = icone_de(&p->icon);
    if (LU(p, SarUiPage, subtitle_key)) {
        r.sous = couper(p->subtitle, 255);
        if (p->subtitle_key) r.sous_cle = couper(p->subtitle_key, 63);
    }
    if (LU(p, SarUiPage, start_entry) && p->start_entry) r.depart = couper(p->start_entry, 63);
    std::lock_guard<std::mutex> lk(g_mx);
    auto& pages = g_gr[g].pages;
    if (!pages.count(r.id) && pages.size() >= 32) {
        journal(g, "ui: page '%s' refused: 32 pages at most", p->id);
        return 0;
    }
    pages[r.id] = std::move(r);
    g_change = true;
    return 1;
}

int ui_nav_item(void* ctx, const SarUiNavItem* n) {
    const int g = greffon_de(ctx);
    if (g < 0 || !n || !LU(n, SarUiNavItem, user)) return 0;
    if (!id_valide(n->id) || !n->page) {
        journal(g, "ui: sidebar entry refused: id '%s'", n->id ? n->id : "(null)");
        return 0;
    }
    std::lock_guard<std::mutex> lk(g_mx);
    Greffe& gr = g_gr[g];
    if (!gr.pages.count(n->page)) {
        journal(g, "ui: sidebar entry '%s' refused: no page '%s' (register the page first)", n->id, n->page);
        return 0;
    }
    NavR r;
    r.page = n->page;
    r.id = n->id;
    r.label = couper(n->label, 127);
    r.drapeaux = n->flags;
    r.badge = n->badge;
    r.ordre = n->order;
    r.build = n->build;
    r.user = n->user;
    if (LU(n, SarUiNavItem, label_key) && n->label_key) r.label_cle = couper(n->label_key, 63);
    for (auto& e : gr.navs)
        if (e.page == r.page && e.id == r.id) {
            r.seq = e.seq;
            e = std::move(r);
            g_change = true;
            return 1;
        }
    if (gr.navs.size() >= 48) {
        journal(g, "ui: sidebar entry '%s' refused: 48 at most", n->id);
        return 0;
    }
    r.seq = ++g_seq;
    gr.navs.push_back(std::move(r));
    g_change = true;
    return 1;
}

int ui_tab(void* ctx, const SarUiTab* t) {
    const int g = greffon_de(ctx);
    if (g < 0 || !t || !LU(t, SarUiTab, user)) return 0;
    const bool cle = LU(t, SarUiTab, title_key) && t->title_key;
    if (!id_valide(t->id) || ((!t->title || !*t->title) && !cle) || (t->where != 0 && t->where != SAR_UI_TAB_OVERLAY)) {
        journal(g, "ui: tab refused: id '%s' (a title and a valid id needed)", t->id ? t->id : "(null)");
        return 0;
    }
    std::lock_guard<std::mutex> lk(g_mx);
    const auto k = std::make_pair(g, std::string(t->id));
    int n = 0;
    for (auto& [kk, o] : g_onglets) n += kk.first == g;
    if (!g_onglets.count(k) && n >= 4) {
        journal(g, "ui: tab '%s' refused: 4 tabs at most", t->id);
        return 0;
    }
    OngletR& o = g_onglets[k];
    if (!o.seq) o.seq = ++g_seq;
    o.g = g;
    o.id = t->id;
    o.titre = couper(t->title, 127);
    o.titre_cle = cle ? couper(t->title_key, 63) : "";
    o.page = t->page ? t->page : "";
    o.badge = t->badge;
    o.ordre = t->order;
    o.drapeaux = t->flags;
    o.build = t->build;
    o.user = t->user;
    g_change = true;
    return 1;
}

int ui_home_item(void* ctx, const SarUiHomeItem* h) {
    // le jeu n'a pas d'écran d'accueil : gardé sans être montré (sar_ui.h)
    const int g = greffon_de(ctx);
    if (g < 0 || !h || !id_valide(h->id)) return 0;
    return 1;
}

int ui_toast(void* ctx, const SarUiToast* t) {
    const int g = greffon_de(ctx);
    if (g < 0 || !t || !LU(t, SarUiToast, user)) return 0;
    if (t->id && !id_valide(t->id)) {
        journal(g, "ui: toast refused: id '%s'", t->id);
        return 0;
    }
    NotifR n;
    n.g = g;
    n.id = t->id ? t->id : "";
    n.titre = couper(t->title, 127);
    n.texte = couper(t->text, 255);
    n.ton = t->tone;
    n.secondes = t->seconds > 0 ? std::min(t->seconds, 600.0f) : 6.0f;
    n.page = t->page ? t->page : "";
    n.activer = t->activate;
    n.user = t->user;
    std::lock_guard<std::mutex> lk(g_mx);
    if (!n.id.empty())
        for (auto& e : g_notifs)
            if (e.g == g && e.id == n.id) {   // même id : remplacée sur place, le décompte repart
                e = std::move(n);
                return 1;
            }
    int du_greffon = 0;
    for (auto& e : g_notifs) du_greffon += e.g == g;
    if (du_greffon >= 4)   // une cinquième remplace la plus ancienne
        for (auto it = g_notifs.begin(); it != g_notifs.end(); ++it)
            if (it->g == g) {
                g_notifs.erase(it);
                break;
            }
    g_notifs.push_back(std::move(n));
    return 1;
}

int ui_remove(void* ctx, uint32_t genre, const char* id) {
    const int g = greffon_de(ctx);
    if (g < 0 || !id) return 0;
    std::lock_guard<std::mutex> lk(g_mx);
    Greffe& gr = g_gr[g];
    int n = 0;
    const bool tout = genre == SAR_UI_ANY;
    if (tout || genre == SAR_UI_PAGE) {
        if (gr.pages.erase(id)) {
            n++;
            const size_t avant = gr.navs.size();
            gr.navs.erase(std::remove_if(gr.navs.begin(), gr.navs.end(), [&](const NavR& e) { return e.page == id; }), gr.navs.end());
            n += (int)(avant - gr.navs.size());
        }
    }
    if (tout || genre == SAR_UI_NAV_ITEM) {
        const char* sl = strchr(id, '/');
        if (sl) {
            const std::string page(id, sl), entree(sl + 1);
            const size_t avant = gr.navs.size();
            gr.navs.erase(std::remove_if(gr.navs.begin(), gr.navs.end(), [&](const NavR& e) { return e.page == page && e.id == entree; }),
                          gr.navs.end());
            n += (int)(avant - gr.navs.size());
        }
    }
    if (tout || genre == SAR_UI_TAB) n += (int)g_onglets.erase({g, id});
    if (tout || genre == SAR_UI_TOAST) {
        const size_t avant = g_notifs.size();
        g_notifs.erase(std::remove_if(g_notifs.begin(), g_notifs.end(), [&](const NotifR& e) { return e.g == g && e.id == id; }),
                       g_notifs.end());
        n += (int)(avant - g_notifs.size());
    }
    if (tout || genre == SAR_UI_ASK) {
        const size_t avant = g_questions.size();
        g_questions.erase(std::remove_if(g_questions.begin(), g_questions.end(), [&](const QuestionR& e) { return e.g == g && e.id == id; }),
                          g_questions.end());
        n += (int)(avant - g_questions.size());
    }
    if (tout || genre == SAR_UI_DOCUMENT) n += (int)gr.documents.erase(id);
    if (n) g_change = true;
    return n;
}

void ui_invalidate(void*) { g_change = true; }

int ui_open(void* ctx, const char* page) {
    const int g = greffon_de(ctx);
    if (g < 0) return 0;
    std::lock_guard<std::mutex> lk(g_mx);
    if (page && strncmp(page, "core:", 5) && !g_gr[g].pages.count(page)) {
        journal(g, "ui: open('%s'): no such page of the mod", page);
        return 0;
    }
    g_ouvertures.push_back({g, page ? page : ""});
    return 1;
}

uint32_t ui_texture_create(void* ctx, int, int, const uint8_t*, int, int) {
    static std::atomic<bool> dit{false};
    if (!dit.exchange(true)) journal((int)((intptr_t)ctx - 1), "ui: textures are not drawn by this runtime yet: texture_create returns 0");
    return 0;
}
int ui_texture_update(void*, uint32_t, const uint8_t*, int) { return 0; }
void ui_texture_destroy(void*, uint32_t) {}

void ui_on_fault(void* ctx, void (*cb)(void*), void* user) {
    const int g = greffon_de(ctx);
    if (g < 0) return;
    std::lock_guard<std::mutex> lk(g_mx);
    g_gr[g].en_faute = cb;
    g_gr[g].faute_user = user;
}
void ui_on_close(void* ctx, void (*cb)(void*), void* user) {
    const int g = greffon_de(ctx);
    if (g < 0) return;
    std::lock_guard<std::mutex> lk(g_mx);
    g_gr[g].a_la_fermeture = cb;
    g_gr[g].fermeture_user = user;
}

int ui_data_dir(void* ctx, char* out, size_t cap) {
    const int g = greffon_de(ctx);
    if (out && cap) *out = 0;
    if (g < 0 || !out) return 0;
    const std::string d = plugin_dossier_donnees(g);
    if (d.empty() || d.size() + 1 > cap) return 0;
    memcpy(out, d.c_str(), d.size() + 1);
    return 1;
}
int ui_open_url(void* ctx, const char* url) {
    const int g = greffon_de(ctx);
    if (g < 0 || !url || (strncmp(url, "http://", 7) && strncmp(url, "https://", 8))) return 0;
    if (menu::hote::ouvrir_url(url)) return 1;
    journal(g, "ui: open_url: the system could not open %s", url);
    menu::avis(url, 12);   // à lire ou recopier
    return 0;
}
int ui_clipboard_set(void* ctx, const char* t) {
    if (greffon_de(ctx) < 0 || !t) return 0;
    return menu::hote::presse_papiers(couper(t, 4095)) ? 1 : 0;
}
int ui_ask(void* ctx, const SarUiAsk* a) {
    const int g = greffon_de(ctx);
    if (g < 0 || !a || !LU(a, SarUiAsk, user) || !id_valide(a->id) || a->n_answers < 1 || a->n_answers > 4 || !a->answers) return 0;
    QuestionR q;
    q.g = g;
    q.id = a->id;
    q.titre = couper(a->title, 127);
    q.texte = ch(a->text);
    for (uint32_t i = 0; i < a->n_answers; i++) q.reponses.push_back(couper(a->answers[i], 127));
    q.style = a->style;
    q.repondre = a->answer;
    q.user = a->user;
    std::lock_guard<std::mutex> lk(g_mx);
    for (auto& e : g_questions)
        if (e.g == g && e.id == q.id) {
            e = std::move(q);
            return 1;
        }
    int n = 0;
    for (auto& e : g_questions) n += e.g == g;
    if (n >= 2) {
        journal(g, "ui: ask '%s' refused: 2 questions waiting at most", a->id);
        return 0;
    }
    g_questions.push_back(std::move(q));
    return 1;
}
int ui_welcome(void* ctx, const SarUiWelcome* w) {
    // l'accueil est celui du launcher, qui ne charge pas encore les greffons : gardé sans être montré (sar_ui.h)
    return greffon_de(ctx) >= 0 && w && id_valide(w->id) ? 1 : 0;
}
int ui_document_set(void* ctx, const char* id, const char* t, size_t len) {
    const int g = greffon_de(ctx);
    if (g < 0 || !id_valide(id)) return 0;
    std::lock_guard<std::mutex> lk(g_mx);
    Greffe& gr = g_gr[g];
    if (!t) {
        gr.documents.erase(id);
        return 1;
    }
    if (!gr.documents.count(id) && gr.documents.size() >= 4) {
        journal(g, "ui: document '%s' refused: 4 at most", id);
        return 0;
    }
    std::string d(t, std::min(len, (size_t)256 * 1024));
    if (len > d.size())
        while (!d.empty() && ((unsigned char)d.back() & 0xC0) == 0x80) d.pop_back();
    gr.documents[id] = std::move(d);
    g_change = true;
    return 1;
}

// ======================================================================== 2. catalogues
// un objet JSON plat de chaînes (sar_ui.h, « Languages ») ; faux : fichier ignoré en entier (ligne dans *ligne)
bool lire_json(const std::string& s, std::map<std::string, std::string>* out, int* ligne, int* rejetes) {
    size_t i = 0;
    if (s.compare(0, 3, "\xEF\xBB\xBF") == 0) i = 3;
    auto lig = [&](size_t p) { return 1 + (int)std::count(s.begin(), s.begin() + (long)std::min(p, s.size()), '\n'); };
    auto blancs = [&] {
        while (i < s.size() && strchr(" \t\r\n", s[i])) i++;
    };
    auto chaine = [&](std::string* r) {
        if (i >= s.size() || s[i] != '"') return false;
        i++;
        while (i < s.size() && s[i] != '"') {
            unsigned char c = (unsigned char)s[i++];
            if (c < 0x20) return false;
            if (c != '\\') {
                r->push_back((char)c);
                continue;
            }
            if (i >= s.size()) return false;
            const char e = s[i++];
            switch (e) {
            case '"': r->push_back('"'); break;
            case '\\': r->push_back('\\'); break;
            case '/': r->push_back('/'); break;
            case 'b': r->push_back('\b'); break;
            case 'f': r->push_back('\f'); break;
            case 'n': r->push_back('\n'); break;
            case 'r': r->push_back('\r'); break;
            case 't': r->push_back('\t'); break;
            case 'u': {
                auto hex4 = [&](uint32_t* v) {
                    if (i + 4 > s.size()) return false;
                    *v = 0;
                    for (int k = 0; k < 4; k++) {
                        const char h = s[i++];
                        *v = *v * 16 + (h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : 99);
                        if (*v > 0xFFFF) return false;
                    }
                    return true;
                };
                uint32_t cp;
                if (!hex4(&cp)) return false;
                if (cp >= 0xD800 && cp < 0xDC00) {   // paire de substitution
                    uint32_t bas;
                    if (i + 2 > s.size() || s[i] != '\\' || s[i + 1] != 'u') return false;
                    i += 2;
                    if (!hex4(&bas) || bas < 0xDC00 || bas >= 0xE000) return false;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (bas - 0xDC00);
                }
                if (cp < 0x80) r->push_back((char)cp);
                else if (cp < 0x800) r->push_back((char)(0xC0 | cp >> 6)), r->push_back((char)(0x80 | (cp & 63)));
                else if (cp < 0x10000)
                    r->push_back((char)(0xE0 | cp >> 12)), r->push_back((char)(0x80 | ((cp >> 6) & 63))), r->push_back((char)(0x80 | (cp & 63)));
                else
                    r->push_back((char)(0xF0 | cp >> 18)), r->push_back((char)(0x80 | ((cp >> 12) & 63))),
                        r->push_back((char)(0x80 | ((cp >> 6) & 63))), r->push_back((char)(0x80 | (cp & 63)));
                break;
            }
            default: return false;
            }
        }
        if (i >= s.size()) return false;
        i++;
        return true;
    };
    blancs();
    if (i >= s.size() || s[i] != '{') return *ligne = lig(i), false;
    i++;
    blancs();
    if (i < s.size() && s[i] == '}') return true;
    while (true) {
        blancs();
        std::string k, v;
        if (!chaine(&k)) return *ligne = lig(i), false;
        blancs();
        if (i >= s.size() || s[i] != ':') return *ligne = lig(i), false;
        i++;
        blancs();
        if (!chaine(&v)) return *ligne = lig(i), false;
        if (id_valide(k.c_str()) && v.size() <= 4095 && out->size() < 8192) (*out)[k] = std::move(v);
        else (*rejetes)++;
        blancs();
        if (i < s.size() && s[i] == ',') {
            i++;
            continue;
        }
        if (i < s.size() && s[i] == '}') return true;
        return *ligne = lig(i), false;
    }
}

// le catalogue d'une langue, lu la première fois (sous g_cat_mx)
Catalogue& catalogue(int g, const std::string& lang) {
    Greffe& gr = g_gr[g];
    Catalogue& c = gr.catalogues[lang];
    if (c.lu) return c;
    c.lu = true;
    const std::string f = gr.dossier + "/i18n/" + lang + ".json";
    FILE* fp = fopen(f.c_str(), "rb");
    if (!fp) return c;
    std::string s;
    char b[16384];
    size_t n;
    while ((n = fread(b, 1, sizeof b, fp)) > 0 && s.size() <= 1024 * 1024) s.append(b, n);
    fclose(fp);
    if (s.size() > 1024 * 1024) {
        journal(g, "ui: %s ignored: over 1 MiB", f.c_str());
        return c;
    }
    int ligne = 0, rejetes = 0;
    std::map<std::string, std::string> t;
    if (!lire_json(s, &t, &ligne, &rejetes)) {
        journal(g, "ui: %s ignored: not a flat JSON object of strings (line %d)", f.c_str(), ligne);
        return c;
    }
    size_t taille = 0;
    for (auto& [k, v] : t) taille += k.size() + v.size();
    if (gr.octets_catalogues + taille > 4 * 1024 * 1024) {
        journal(g, "ui: %s ignored: the mod's catalogues would pass 4 MiB", f.c_str());
        return c;
    }
    gr.octets_catalogues += taille;
    c.textes = std::move(t);
    if (rejetes) journal(g, "ui: %s: %d entr%s left out (key or text not allowed)", f.c_str(), rejetes, rejetes > 1 ? "ies" : "y");
    return c;
}
// langues à essayer : celle du menu (forme des catalogues), sa base, puis en
std::vector<std::string> langues() {
    std::string l = language_code();
    if (l == "en-US" || l == "en-GB") l = "en";
    std::vector<std::string> v{l};
    const size_t tiret = l.find('-');
    if (tiret != std::string::npos) v.push_back(l.substr(0, tiret));
    if (std::find(v.begin(), v.end(), "en") == v.end()) v.push_back("en");
    return v;
}
const char* texte_de(int g, const char* cle, const char* repli) {
    if (g < 0 || !id_valide(cle)) return repli;
    std::lock_guard<std::mutex> lk(g_cat_mx);
    for (const std::string& l : langues()) {
        Catalogue& c = catalogue(g, l);
        auto it = c.textes.find(cle);
        if (it != c.textes.end() && !it->second.empty()) return it->second.c_str();
    }
    return repli;
}
std::string remplacer(const char* t, const char* const* noms, const char* const* valeurs, int n) {
    std::string r;
    if (!t) return r;
    n = std::clamp(n, 0, 16);
    for (const char* p = t; *p;) {
        if (*p == '{') {
            const char* f = strchr(p, '}');
            bool fait = false;
            if (f && noms)
                for (int k = 0; k < n && !fait; k++)
                    if (noms[k] && (size_t)(f - p - 1) == strlen(noms[k]) && !strncmp(p + 1, noms[k], f - p - 1)) {
                        if (valeurs && valeurs[k]) r += valeurs[k];
                        p = f + 1;
                        fait = true;
                    }
            if (fait) continue;
        }
        r.push_back(*p++);
    }
    return r;
}
const char* ui_text(void* ctx, const char* key, const char* fallback) { return texte_de(greffon_de(ctx), key, fallback); }
size_t ui_format(void* ctx, const char* key, const char* fallback, const char* const* names, const char* const* values, int n,
                 char* out, size_t cap) {
    const char* t = texte_de(greffon_de(ctx), key, fallback);
    if (!out || !cap) return 0;
    const std::string r = couper(remplacer(t, names, values, n).c_str(), cap - 1);
    memcpy(out, r.c_str(), r.size() + 1);
    return r.size();
}
// titre d'après une clé de catalogue, sinon le texte donné
std::string titre_de(int g, const std::string& titre, const std::string& cle) {
    if (!cle.empty()) {
        const char* t = texte_de(g, cle.c_str(), nullptr);
        if (t) return t;
    }
    return titre;
}

int ui_popup(void* ctx, const char* page) {
    const int g = greffon_de(ctx);
    if (g < 0) return 0;
    std::lock_guard<std::mutex> lk(g_mx);
    if (page && !g_gr[g].pages.count(page)) {
        journal(g, "ui: popup('%s'): no such page of the mod", page);
        return 0;
    }
    g_surgissantes.push_back({g, page ? page : ""});
    return 1;
}

void remplir_table(int g) {
    Greffe& gr = g_gr[g];
    SarUiApi& a = gr.api;
    a = SarUiApi{};
    a.size = sizeof(SarUiApi);
    a.version = SAR_UI_VERSION;
    a.host = SAR_UI_HOST_GAME;
    a.ctx = (void*)(intptr_t)(g + 1);
    gr.mod = plugin_mod(g);
    gr.dossier = plugin_dossier(g);
    gr.port = plugin_version_port();
    gr.langue = langues()[0];
    a.port_version = gr.port.c_str();
    a.mod_dir = gr.dossier.c_str();
    a.mod_name = gr.mod.c_str();
    a.language = gr.langue.c_str();
    a.profile_name = "";
    a.log = ui_log;
    a.setting_get = ui_setting_get;
    a.setting_set = ui_setting_set;
    a.i18n = ui_i18n;
    a.page = ui_page;
    a.nav_item = ui_nav_item;
    a.tab = ui_tab;
    a.home_item = ui_home_item;
    a.toast = ui_toast;
    a.remove = ui_remove;
    a.invalidate = ui_invalidate;
    a.open = ui_open;
    a.texture_create = ui_texture_create;
    a.texture_update = ui_texture_update;
    a.texture_destroy = ui_texture_destroy;
    a.on_fault = ui_on_fault;
    a.on_close = ui_on_close;
    a.data_dir = ui_data_dir;
    a.open_url = ui_open_url;
    a.clipboard_set = ui_clipboard_set;
    a.ask = ui_ask;
    a.welcome = ui_welcome;
    a.document_set = ui_document_set;
    a.text = ui_text;
    a.format = ui_format;
    a.popup = ui_popup;
}

// ======================================================================== 3. constructeur
enum Genre {
    D_SECTION, D_TITRE, D_TEXTE, D_OCCUPE, D_ESPACE, D_IMAGE, D_TOILE, D_PROGRES, D_DOCUMENT, D_LISTE_VIDE,
    // ceux qui prennent le focus
    D_BASCULE, D_CHOIX, D_PLAGE, D_SAISIE, D_ACTION, D_BOUTON, D_CARTE, D_ELEMENT,
};
struct Desc {
    Genre g = D_TEXTE;
    std::string id, label, valeur, aide, detail, sous;
    uint32_t ton = 0, style = 0, drapeaux = 0;
    bool inerte = false;
    int badge = 0;
    std::vector<std::string> noms;   // choix ; actions d'un élément de liste
    int courant = 0;
    double lo = 0, hi = 1, pas = 1, v = 0;
    std::string fmt;
    float part = 0, hauteur = 0;
    bool focalisable() const { return g >= D_BASCULE && !inerte; }
};

// ce que le joueur a fait, rendu au build suivant
struct Valeur {
    int i = 0;
    double d = 0;
    std::string s;
};
struct Etat {
    std::map<std::string, Valeur> changes;
    std::set<std::string> actives;
    std::map<std::string, int> elements;    // élément de liste : 1 lui-même, 2 + i son action i
    std::map<std::string, int> reponses;    // question d'un build : 1 + i, ou -1
    bool premier = true;                    // opened
    std::string focus;                      // id de l'élément qui a le focus
    int sous_focus = 0;                     // élément de liste : 0 lui-même, 1 + i l'action i
    float defil = 0;
    std::string nav;                        // entrée choisie d'une page à barre latérale
    bool dans_nav = false;
    // la question du dernier build (MkwUiBuilder.ask) : la première d'un build
    bool question = false;
    std::string q_id, q_titre, q_texte;
    std::vector<std::string> q_reponses;
    uint32_t q_style = 0;
    int q_choix = 0;
};

struct Cons {
    SarUiBuilder b;   // en tête : le greffon nous rend ce pointeur
    int g = -1;
    Etat* e = nullptr;
    std::vector<Desc>* out = nullptr;
    bool inerte = false;
    std::deque<std::string> textes;   // résultats de trf, valides jusqu'à la fin du build
    size_t octets = 0;
    bool trop = false;
    bool question = false;
    std::string langue;
};
Cons* cons(const SarUiBuilder* b) { return (Cons*)(void*)b; }

Desc* ajouter(const SarUiBuilder* b, Genre g, const char* id = nullptr) {
    Cons* c = cons(b);
    if (c->out->size() >= 512) {
        if (!c->trop) journal(c->g, "ui: a build gave over 512 descriptors: the rest is left out");
        c->trop = true;
        return nullptr;
    }
    c->out->push_back(Desc{});
    Desc& d = c->out->back();
    d.g = g;
    d.inerte = c->inerte;
    if (id) d.id = couper(id, 63);
    return &d;
}
std::string tx(const SarUiBuilder* b, const char* t) {
    Cons* c = cons(b);
    std::string r = ch(t);
    if (c->octets + r.size() > 64 * 1024) r.clear();
    c->octets += r.size();
    return r;
}
bool changement(const SarUiBuilder* b, const char* id, Valeur* v) {
    Etat* e = cons(b)->e;
    if (!id) return false;
    auto it = e->changes.find(id);
    if (it == e->changes.end()) return false;
    *v = it->second;
    e->changes.erase(it);
    return true;
}
bool active(const SarUiBuilder* b, const char* id) {
    return id && cons(b)->e->actives.erase(id) > 0;
}

void b_section(const SarUiBuilder* b, const char* t) {
    if (Desc* d = ajouter(b, D_SECTION)) d->label = tx(b, t);
}
void b_heading(const SarUiBuilder* b, const char* t) {
    if (Desc* d = ajouter(b, D_TITRE)) d->label = tx(b, t);
}
void b_text(const SarUiBuilder* b, uint32_t ton, const char* t) {
    if (Desc* d = ajouter(b, D_TEXTE)) d->label = tx(b, t), d->ton = ton;
}
void b_busy(const SarUiBuilder* b, const char* t) {
    if (Desc* d = ajouter(b, D_OCCUPE)) d->label = tx(b, t);
}
void b_spacer(const SarUiBuilder* b, float h) {
    if (Desc* d = ajouter(b, D_ESPACE)) d->hauteur = std::clamp(h, 0.0f, 2000.0f);
}
void b_image(const SarUiBuilder* b, uint32_t, float w, float h) {
    if (Desc* d = ajouter(b, D_IMAGE)) d->hauteur = std::clamp(h, 0.0f, 2000.0f), d->part = w;
}
void b_disabled(const SarUiBuilder* b, int on) { cons(b)->inerte = on != 0; }

int b_row_toggle(const SarUiBuilder* b, const char* id, const char* label, const char* aide, int* on) {
    Valeur v;
    int r = 0;
    if (on && changement(b, id, &v)) *on = v.i, r = 1;
    if (Desc* d = ajouter(b, D_BASCULE, id)) {
        d->label = tx(b, label);
        d->aide = tx(b, aide);
        d->courant = on && *on ? 1 : 0;
    }
    return r;
}
int b_row_choice(const SarUiBuilder* b, const char* id, const char* label, const char* aide, const char* const* noms, int n,
                 int* courant) {
    Valeur v;
    int r = 0;
    n = std::clamp(n, 0, 64);
    if (courant && changement(b, id, &v) && v.i >= 0 && v.i < n) *courant = v.i, r = 1;
    if (Desc* d = ajouter(b, D_CHOIX, id)) {
        d->label = tx(b, label);
        d->aide = tx(b, aide);
        for (int k = 0; k < n && noms; k++) d->noms.push_back(couper(noms[k], 127));
        d->courant = courant ? *courant : -1;
        d->valeur = d->courant >= 0 && d->courant < n ? d->noms[d->courant] : "";
    }
    return r;
}
std::string formater(const std::string& fmt, double v) {
    char t[64];
    const std::string f = fmt.empty() ? "%g" : fmt;
    // une seule conversion de double attendue ; un format qui en demande autre chose est remplacé
    int conv = 0;
    bool ok = true;
    for (size_t i = 0; i < f.size(); i++)
        if (f[i] == '%') {
            if (i + 1 < f.size() && f[i + 1] == '%') {
                i++;
                continue;
            }
            size_t j = i + 1;
            while (j < f.size() && strchr("0123456789.+- #", f[j])) j++;
            if (j >= f.size() || !strchr("fFeEgG", f[j])) ok = false;
            conv++;
            i = j;
        }
    snprintf(t, sizeof t, ok && conv == 1 ? f.c_str() : "%g", v);
    return t;
}
int b_row_range(const SarUiBuilder* b, const char* id, const char* label, const char* aide, double lo, double hi, double pas,
                const char* fmt, double* valeur) {
    Valeur v;
    int r = 0;
    if (valeur && changement(b, id, &v)) *valeur = v.d, r = 1;
    if (Desc* d = ajouter(b, D_PLAGE, id)) {
        d->label = tx(b, label);
        d->aide = tx(b, aide);
        d->lo = std::min(lo, hi);
        d->hi = std::max(lo, hi);
        d->pas = pas > 0 ? pas : (d->hi - d->lo) / 20;
        d->v = valeur ? std::clamp(*valeur, d->lo, d->hi) : d->lo;
        d->fmt = fmt ? couper(fmt, 31) : "";
        d->valeur = formater(d->fmt, d->v);
        d->part = d->hi > d->lo ? (float)((d->v - d->lo) / (d->hi - d->lo)) : 0;
    }
    return r;
}
int saisie_commune(const SarUiBuilder* b, const char* id, const char* label, const char* indice, char* buf, int cap,
                   uint32_t drapeaux, int min_car, int max_car, const char* regle) {
    Valeur v;
    int r = 0;
    cap = std::clamp(cap, 0, 256);
    if (buf && cap > 0 && changement(b, id, &v)) {
        const std::string s = couper(v.s.c_str(), (size_t)cap - 1);
        memcpy(buf, s.c_str(), s.size() + 1);
        r = 1;
    }
    if (Desc* d = ajouter(b, D_SAISIE, id)) {
        d->label = tx(b, label);
        d->sous = tx(b, indice);
        d->valeur = buf && cap > 0 ? couper(buf, (size_t)cap - 1) : "";
        d->drapeaux = drapeaux;
        d->courant = max_car > 0 ? std::min(max_car, cap - 1) : cap - 1;   // caractères au plus
        d->badge = min_car;
        d->aide = tx(b, regle);
    }
    return r;
}
int b_row_text(const SarUiBuilder* b, const char* id, const char* label, const char* indice, char* buf, int cap, uint32_t drapeaux) {
    return saisie_commune(b, id, label, indice, buf, cap, drapeaux, 0, 0, nullptr);
}
int b_row_text2(const SarUiBuilder* b, const char* id, const char* label, const char* indice, char* buf, int cap,
                const SarUiTextRule* regle) {
    if (!regle || !LU(regle, SarUiTextRule, rule)) return saisie_commune(b, id, label, indice, buf, cap, 0, 0, 0, nullptr);
    return saisie_commune(b, id, label, indice, buf, cap, regle->flags, regle->min_chars, regle->max_chars, regle->rule);
}
int b_row_action(const SarUiBuilder* b, const char* id, const char* label, const char* valeur, const char* aide) {
    const int r = active(b, id);
    if (Desc* d = ajouter(b, D_ACTION, id)) d->label = tx(b, label), d->valeur = tx(b, valeur), d->aide = tx(b, aide);
    return r;
}
int b_button(const SarUiBuilder* b, const char* id, const char* label, uint32_t style) {
    const int r = active(b, id);
    if (Desc* d = ajouter(b, D_BOUTON, id)) d->label = tx(b, label), d->style = style;
    return r;
}
int b_card(const SarUiBuilder* b, const char* id, const char* titre, const char* texte, const SarUiIcon*, uint32_t ton) {
    const int r = active(b, id);
    if (Desc* d = ajouter(b, D_CARTE, id)) d->label = tx(b, titre), d->sous = tx(b, texte), d->ton = ton;
    return r;
}
void b_list_begin(const SarUiBuilder* b, const char* id, const char* vide) {
    // la liste vide montre son texte : mis en attente, retiré au premier élément
    if (Desc* d = ajouter(b, D_LISTE_VIDE, id)) d->label = tx(b, vide);
}
int element(const SarUiBuilder* b, const char* id, const char* titre, const char* detail, const char* sous, int32_t badge,
            uint32_t ton, uint32_t drapeaux, const char* const* actions, int n) {
    Cons* c = cons(b);
    if (!c->out->empty() && c->out->back().g == D_LISTE_VIDE) c->out->pop_back();
    int r = 0;
    if (id) {
        auto it = c->e->elements.find(id);
        if (it != c->e->elements.end()) r = it->second, c->e->elements.erase(it);
    }
    if (Desc* d = ajouter(b, D_ELEMENT, id)) {
        d->label = tx(b, titre);
        d->detail = tx(b, detail);
        d->sous = tx(b, sous);
        d->badge = badge;
        d->ton = ton;
        d->drapeaux = drapeaux;
        if (drapeaux & SAR_UI_DISABLED) d->inerte = true;
        for (int k = 0; k < std::clamp(n, 0, 4) && actions; k++) d->noms.push_back(couper(actions[k], 63));
    }
    return r;
}
int b_list_item(const SarUiBuilder* b, const char* id, const char* titre, const char* detail, const SarUiIcon*, int32_t badge,
                const char* const* actions, int n) {
    return element(b, id, titre, detail, nullptr, badge, 0, 0, actions, n);
}
int b_list_item2(const SarUiBuilder* b, const SarUiListItem* it) {
    if (!it || !LU(it, SarUiListItem, n_actions)) return 0;
    return element(b, it->id, it->title, it->detail, it->subtitle, it->badge, it->tone, it->flags, it->actions, it->n_actions);
}
void b_list_end(const SarUiBuilder*) {}
void b_canvas(const SarUiBuilder* b, const char*, float, float h, SarUiDrawFn, void*) {
    if (Desc* d = ajouter(b, D_TOILE)) d->hauteur = std::clamp(h, 0.0f, 2000.0f);
}
int b_was_activated(const SarUiBuilder* b, const char* id) { return active(b, id); }
void b_progress(const SarUiBuilder* b, const char* label, float part, const char* texte, uint32_t ton) {
    if (Desc* d = ajouter(b, D_PROGRES)) {
        d->label = tx(b, label);
        d->valeur = tx(b, texte);
        d->part = part == part ? part : -1;   // NaN : la roue
        d->ton = ton;
        if (d->valeur.empty() && d->part >= 0) d->valeur = std::to_string((int)std::lround(std::clamp(d->part, 0.0f, 1.0f) * 100)) + " %";
    }
}
int b_ask(const SarUiBuilder* b, const char* id, const char* titre, const char* texte, const char* const* reponses, int n,
          uint32_t style) {
    Cons* c = cons(b);
    if (!id || n < 1 || n > 4 || !reponses) return 0;
    auto it = c->e->reponses.find(id);
    if (it != c->e->reponses.end()) {
        const int r = it->second;
        c->e->reponses.erase(it);
        return r;
    }
    if (c->question) return 0;   // une seule par build : la première
    c->question = true;
    Etat& e = *c->e;
    if (!e.question || e.q_id != id) e.q_choix = n;   // le focus commence sur Annuler
    e.question = true;
    e.q_id = couper(id, 63);
    e.q_titre = tx(b, titre);
    e.q_texte = tx(b, texte);
    e.q_reponses.clear();
    for (int k = 0; k < n; k++) e.q_reponses.push_back(couper(reponses[k], 127));
    e.q_style = style;
    return 0;
}
void b_document(const SarUiBuilder* b, const char* doc) {
    if (Desc* d = ajouter(b, D_DOCUMENT, doc)) d->id = doc ? couper(doc, 63) : "";
}
const char* b_tr(const SarUiBuilder* b, const char* cle, const char* repli) { return texte_de(cons(b)->g, cle, repli); }
const char* b_trf(const SarUiBuilder* b, const char* cle, const char* repli, const char* const* noms, const char* const* valeurs, int n) {
    Cons* c = cons(b);
    c->textes.push_back(couper(remplacer(texte_de(c->g, cle, repli), noms, valeurs, n).c_str(), 1023));
    return c->textes.back().c_str();
}
// colonnes : les descripteurs suivent les uns sous les autres (la colonne du menu est étroite : comme sous 900 unités)
void b_column(const SarUiBuilder*, const SarUiColumn*) {}
void b_columns_end(const SarUiBuilder*) {}

// un build du greffon g : fn(b, user) → descripteurs (sans g_mx : le greffon peut inscrire pendant son build)
void construire(int g, SarUiBuildFn fn, void* user, Etat& e, std::vector<Desc>& out) {
    if (!fn) return;
    Cons c;
    SarUiBuilder& b = c.b;
    b.size = sizeof(SarUiBuilder);
    b.host = SAR_UI_HOST_GAME;
    b.scale = 1;
    b.opened = e.premier ? 1 : 0;
    c.langue = langues()[0];
    b.language = c.langue.c_str();
    b.profile_name = "";
    b.section = b_section;
    b.text = b_text;
    b.busy = b_busy;
    b.spacer = b_spacer;
    b.image = b_image;
    b.disabled = b_disabled;
    b.row_toggle = b_row_toggle;
    b.row_choice = b_row_choice;
    b.row_range = b_row_range;
    b.row_text = b_row_text;
    b.row_action = b_row_action;
    b.button = b_button;
    b.card = b_card;
    b.list_begin = b_list_begin;
    b.list_item = b_list_item;
    b.list_end = b_list_end;
    b.canvas = b_canvas;
    b.was_activated = b_was_activated;
    b.list_item2 = b_list_item2;
    b.row_text2 = b_row_text2;
    b.progress = b_progress;
    b.ask = b_ask;
    b.document = b_document;
    b.tr = b_tr;
    b.trf = b_trf;
    b.column = b_column;
    b.columns_end = b_columns_end;
    b.heading = b_heading;
    c.g = g;
    c.e = &e;
    c.out = &out;
    fn(&b, user);
}

// ======================================================================== 4. pages, mise en page, dessin, entrées
using namespace menu;
using namespace menu::ui;

struct Surface {
    int g = -1;                // -1 : la liste des mods (onglet Mods)
    std::string page;          // vide : le build d'un onglet sans page
    std::string onglet;        // onglet d'un greffon (build sans page)
    Etat etat;
    std::vector<Desc> descs;
    std::vector<std::string> nav_ids, nav_labels;   // barre latérale
    std::string titre, sous;
    uint32_t disposition = SAR_UI_LAYOUT_CONTENT;
    uint32_t present = SAR_UI_PRESENT_PAGE;
};

std::vector<Surface> g_pile;                  // la page à la racine de l'onglet, puis celles ouvertes au-dessus
int g_onglet = -1;                            // -1 Mods, sinon l'onglet de greffon numéro k
std::unique_ptr<Surface> g_surg;              // fenêtre surgissante (popup, page en tiroir)
bool g_surg_seule = false;                    // ouverte menu fermé
std::vector<std::string> g_mods_ids;          // onglet Mods : mod de chaque ligne
bool g_saisie = false;                        // une ligne de texte prend le clavier
std::string g_saisie_tampon;
struct Boite {
    float y0, y1;
    int desc;
};
struct Zone {
    ImVec2 a, b;
    Surface* s;
    int desc;      // -1 : une entrée de la barre latérale (nav)
    int nav = -1;
};
std::vector<Zone> g_zones;

// question en cours (MkwUiApi.ask) : la première de la file
bool g_q_actif = false;
int g_q_choix = 0;

std::vector<OngletR> onglets_tries() {
    std::vector<OngletR> v;
    for (auto& [k, o] : g_onglets)
        if (!(o.drapeaux & SAR_UI_HIDDEN) && o.g >= 0 && plugin_actif(o.g) && !g_gr[o.g].ferme) v.push_back(o);
    std::stable_sort(v.begin(), v.end(), [](const OngletR& a, const OngletR& b) { return a.ordre != b.ordre ? a.ordre < b.ordre : a.seq < b.seq; });
    return v;
}

// relit la surface d'après le registre et la construit (fil qui présente)
void rafraichir(Surface& s) {
    s.descs.clear();
    s.nav_ids.clear();
    s.nav_labels.clear();
    if (s.g < 0) {   // l'onglet Mods : un mod par ligne
        g_mods_ids.clear();
        std::set<std::string> vus;
        for (int g = 0; g < plugin_nombre(); g++) {
            const std::string mod = plugin_mod(g);
            if (!vus.insert(mod).second) continue;
            bool options = false, actif = false;
            int greffon = -1;
            for (int k = 0; k < plugin_nombre(); k++)
                if (plugin_mod(k) == mod && plugin_actif(k)) {
                    actif = true;
                    std::lock_guard<std::mutex> lk(g_mx);
                    if (g_gr[k].pages.count("options")) options = true, greffon = k;
                }
            Desc d;
            d.g = D_ACTION;
            d.id = "mod:" + mod;
            d.label = mod;
            d.valeur = !actif ? T("Not loaded", "Non chargé") : options ? T("Options", "Options") : T("Loaded", "Chargé");
            d.aide = std::string(plugin_dossier(g)) +
                     (!actif ? T("\nThe mod declined to load: see recomp_run.log.", "\nLe mod a refusé de se charger : voir recomp_run.log.")
                      : options ? "" : T("\nThis mod has no options page.", "\nCe mod n'a pas de page d'options."));
            d.inerte = !actif;
            d.courant = greffon;
            s.descs.push_back(d);
            g_mods_ids.push_back(mod);
        }
        if (s.descs.empty()) {
            Desc d;
            d.g = D_TEXTE;
            d.label = T("No mod is enabled. Put a mod in the game folder's mods/ and enable it in recomp.ini (mods = ...) or "
                        "with --mod <name>.",
                        "Aucun mod activé. Mettre un mod dans mods/ du dossier du jeu et l'activer dans recomp.ini (mods = ...) "
                        "ou avec --mod <nom>.");
            d.ton = SAR_UI_TONE_DIM;
            s.descs.push_back(d);
        }
        s.titre = T("Mods", "Mods");
        return;
    }
    SarUiBuildFn fn = nullptr, fn_nav = nullptr;
    void *user = nullptr, *user_nav = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        Greffe& gr = g_gr[s.g];
        if (!s.page.empty()) {
            auto it = gr.pages.find(s.page);
            if (it == gr.pages.end()) return;
            const PageR& p = it->second;
            fn = p.build, user = p.user;
            s.titre = titre_de(s.g, p.titre, p.titre_cle);
            s.sous = titre_de(s.g, p.sous, p.sous_cle);
            s.disposition = p.disposition;
            s.present = p.present;
            if (p.disposition == SAR_UI_LAYOUT_SIDEBAR_CONTENT) {
                std::vector<const NavR*> v;
                for (auto& n : gr.navs)
                    if (n.page == s.page && !(n.drapeaux & SAR_UI_HIDDEN)) v.push_back(&n);
                std::stable_sort(v.begin(), v.end(), [](const NavR* a, const NavR* b) { return a->ordre != b->ordre ? a->ordre < b->ordre : a->seq < b->seq; });
                const NavR* choisie = nullptr;
                for (const NavR* n : v) {
                    s.nav_ids.push_back(n->id);
                    s.nav_labels.push_back(titre_de(s.g, n->label, n->label_cle));
                    if (n->id == s.etat.nav) choisie = n;
                }
                if (!choisie && !v.empty()) {
                    for (const NavR* n : v)
                        if (n->id == p.depart) choisie = n;
                    if (!choisie) choisie = v[0];
                    s.etat.nav = choisie->id;
                }
                if (choisie) fn_nav = choisie->build, user_nav = choisie->user;
            }
        } else {
            auto it = g_onglets.find({s.g, s.onglet});
            if (it == g_onglets.end()) return;
            fn = it->second.build, user = it->second.user;
            s.titre = titre_de(s.g, it->second.titre, it->second.titre_cle);
        }
    }
    s.etat.question = false;
    construire(s.g, fn, user, s.etat, s.descs);
    construire(s.g, fn_nav, user_nav, s.etat, s.descs);
    s.etat.premier = false;
}

Surface surface_page(int g, const std::string& page) {
    Surface s;
    s.g = g;
    s.page = page;
    return s;
}

// ---- focus
std::vector<int> focalisables(const Surface& s) {
    std::vector<int> v;
    for (int i = 0; i < (int)s.descs.size(); i++)
        if (s.descs[i].focalisable()) v.push_back(i);
    return v;
}
int index_focus(const Surface& s) {
    const std::vector<int> f = focalisables(s);
    if (f.empty()) return -1;
    for (int i : f)
        if (!s.etat.focus.empty() && s.descs[i].id == s.etat.focus) return i;
    return f[0];
}
void deplacer_focus(Surface& s, int sens) {
    const std::vector<int> f = focalisables(s);
    if (f.empty()) {   // rien à choisir : la page défile
        s.etat.defil += sens * 60.0f;
        return;
    }
    const int cur = index_focus(s);
    int k = (int)(std::find(f.begin(), f.end(), cur) - f.begin());
    k = std::clamp(k + sens, 0, (int)f.size() - 1);
    s.etat.focus = s.descs[f[k]].id;
    s.etat.sous_focus = 0;
}

// une valeur changée par le joueur : rendue au prochain build par sa ligne
void changer(Surface& s, const Desc& d, const Valeur& v) {
    if (d.id.empty()) return;
    s.etat.changes[d.id] = v;
    g_change = true;
}

void ouvrir_page_de(int g, const std::string& page);

void valider(Surface& s, Desc& d, int sens = 0) {
    if (d.inerte) return;
    Valeur v;
    switch (d.g) {
    case D_BASCULE:
        v.i = d.courant ? 0 : 1;
        changer(s, d, v);
        break;
    case D_CHOIX:
        if (d.noms.empty()) break;
        v.i = ((d.courant < 0 ? 0 : d.courant) + (sens < 0 ? -1 : 1) + (int)d.noms.size()) % (int)d.noms.size();
        changer(s, d, v);
        break;
    case D_PLAGE:
        v.d = std::clamp(d.v + (sens < 0 ? -d.pas : d.pas), d.lo, d.hi);
        changer(s, d, v);
        break;
    case D_SAISIE:
        g_saisie = true;
        g_saisie_tampon = d.valeur;
        break;
    case D_ELEMENT:
        s.etat.elements[d.id] = s.etat.sous_focus == 0 ? 1 : 1 + s.etat.sous_focus;
        g_change = true;
        break;
    case D_ACTION:
        if (s.g < 0) {   // onglet Mods : la page « options » du mod
            if (d.courant >= 0) ouvrir_page_de(d.courant, "options");
            break;
        }
        [[fallthrough]];
    default:
        if (!d.id.empty()) s.etat.actives.insert(d.id), g_change = true;
        break;
    }
}

Surface* surface_active() {
    if (g_surg) return g_surg.get();
    return g_pile.empty() ? nullptr : &g_pile.back();
}

void ouvrir_page_de(int g, const std::string& page) {
    uint32_t present = SAR_UI_PRESENT_PAGE;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        auto it = g_gr[g].pages.find(page);
        if (it == g_gr[g].pages.end()) return;
        present = it->second.present;
    }
    if (present == SAR_UI_PRESENT_PAGE) {
        g_surg.reset();
        g_pile.push_back(surface_page(g, page));
    } else {   // tiroir et fenêtre surgissante : par-dessus ce qui est à l'écran
        g_surg = std::make_unique<Surface>(surface_page(g, page));
        g_surg->present = present;
    }
}

// ---- mise en page : la hauteur de chaque descripteur à la largeur l
float unite_k(const Ctx& c) { return c.s * 720.0f / 1080.0f; }   // unités de sar_ui.h (1080 lignes) → pixels
std::string doc_de(const Surface& s, const std::string& id) {
    std::lock_guard<std::mutex> lk(g_mx);
    if (s.g < 0) return "";
    auto it = g_gr[s.g].documents.find(id);
    return it == g_gr[s.g].documents.end() ? "" : it->second;
}
// document : du Markdown simple → blocs (titre, puce, paragraphe)
struct Bloc {
    int genre;   // 0 paragraphe, 1 titre, 2 puce
    std::string t;
};
std::vector<Bloc> blocs_de(const std::string& doc) {
    std::vector<Bloc> v;
    std::string para;
    auto fin_para = [&] {
        if (!para.empty()) v.push_back({0, para});
        para.clear();
    };
    auto propre = [](std::string l) {
        for (size_t p; (p = l.find("**")) != std::string::npos;) l.erase(p, 2);
        for (size_t p = 0; (p = l.find('[', p)) != std::string::npos;) {   // [texte](adresse) → texte (adresse)
            const size_t f = l.find("](", p), g = f == std::string::npos ? f : l.find(')', f);
            if (f == std::string::npos || g == std::string::npos) break;
            l = l.substr(0, p) + l.substr(p + 1, f - p - 1) + " (" + l.substr(f + 2, g - f - 2) + ")" + l.substr(g + 1);
            p++;
        }
        return l;
    };
    size_t i = 0;
    while (i <= doc.size()) {
        size_t f = doc.find('\n', i);
        if (f == std::string::npos) f = doc.size();
        std::string l = doc.substr(i, f - i);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        i = f + 1;
        if (l.find_first_not_of(" \t") == std::string::npos) {
            fin_para();
        } else if (l[0] == '#') {
            fin_para();
            size_t k = l.find_first_not_of('#');
            v.push_back({1, propre(k == std::string::npos ? "" : l.substr(l.find_first_not_of(' ', k) == std::string::npos ? k : l.find_first_not_of(' ', k)))});
        } else if (l.compare(0, 2, "- ") == 0 || l.compare(0, 2, "* ") == 0) {
            fin_para();
            v.push_back({2, propre(l.substr(2))});
        } else {
            para += (para.empty() ? "" : " ") + propre(l);
        }
        if (f == doc.size()) break;
    }
    fin_para();
    return v;
}
float hauteur(Ctx& c, const Surface& s, const Desc& d, float l) {
    const float u = c.s;
    switch (d.g) {
    case D_SECTION: return 36 * u;
    case D_TITRE: return paragraphe(c, c.f.titre, 22 * u, ImVec2(0, 0), 0, d.label.c_str(), l, false) + 14 * u;
    case D_TEXTE: return paragraphe(c, c.f.texte, 16 * u, ImVec2(0, 0), 0, d.label.c_str(), l, false) + 10 * u;
    case D_OCCUPE: return 34 * u;
    case D_ESPACE: return d.hauteur * unite_k(c);
    case D_IMAGE:
    case D_TOILE: return d.hauteur * unite_k(c);
    case D_PROGRES: return 40 * u;
    case D_LISTE_VIDE: return 34 * u;
    case D_CARTE: return 34 * u + (d.sous.empty() ? 0 : paragraphe(c, c.f.texte, 14 * u, ImVec2(0, 0), 0, d.sous.c_str(), l - 28 * u, false)) + 14 * u;
    case D_ELEMENT: return (d.sous.empty() ? 44 : 58) * u;
    case D_BOUTON: return 48 * u;
    case D_DOCUMENT: {
        float h = 0;
        for (const Bloc& b : blocs_de(doc_de(s, d.id)))
            h += paragraphe(c, b.genre == 1 ? c.f.titre : c.f.texte, b.genre == 1 ? 19 * u : 15 * u, ImVec2(0, 0), 0, b.t.c_str(),
                            l - (b.genre == 2 ? 18 * u : 0), false) + 10 * u;
        return h;
    }
    default: return 40 * u;   // les lignes
    }
}

ImU32 couleur_ton(uint32_t ton) {
    switch (ton) {
    case SAR_UI_TONE_DIM: return kGris;
    case SAR_UI_TONE_INFO: return rvb(0x7FD4FF);
    case SAR_UI_TONE_OK: return kVert;
    case SAR_UI_TONE_WARN: return kAmbre;
    case SAR_UI_TONE_ERROR: return rvb(0xFF6B6B);
    default: return kTexte;
    }
}
void roue(Ctx& c, ImVec2 m, float r) {   // la roue du runtime : un arc qui tourne
    const double t = std::chrono::duration<double>(Horloge::now().time_since_epoch()).count();
    const float a0 = (float)std::fmod(t * 5.0, 6.2831853);
    c.d->PathArcTo(m, r, a0, a0 + 4.2f, 24);
    c.d->PathStroke(kVert, 0, std::max(1.5f, r * 0.25f));
}

// dessine les descripteurs de s dans [a, b] ; aide : la description de l'élément qui a le focus
void dessiner_descs(Ctx& c, Surface& s, ImVec2 a, ImVec2 b, std::string* aide, bool focus_actif) {
    const float u = c.s, bord = 22 * u, l = b.x - a.x - 2 * bord, px = 18 * u;
    std::vector<Boite> boites;
    float y = 0;
    for (int i = 0; i < (int)s.descs.size(); i++) {
        const float h = hauteur(c, s, s.descs[i], l);
        boites.push_back({y, y + h, i});
        y += h;
    }
    const float total = y, vue = b.y - a.y - 8 * u;
    const int f = index_focus(s);
    if (f >= 0 && focus_actif) {   // le focus reste visible
        const Boite& bf = boites[f];
        if (bf.y0 < s.etat.defil) s.etat.defil = bf.y0;
        if (bf.y1 > s.etat.defil + vue) s.etat.defil = bf.y1 - vue;
    }
    s.etat.defil = std::clamp(s.etat.defil, 0.0f, std::max(0.0f, total - vue));
    const float y0 = a.y + 4 * u - s.etat.defil;
    c.d->PushClipRect(a, b, true);
    const float trait = std::max(1.0f, u);
    for (const Boite& bx : boites) {
        const float ya = y0 + bx.y0, yb = y0 + bx.y1, ym = (ya + yb) * 0.5f;
        if (yb < a.y || ya > b.y) continue;
        Desc& d = s.descs[bx.desc];
        const bool foc = focus_actif && bx.desc == f;
        if (foc && aide) *aide = d.aide;
        const ImU32 texte_col = d.inerte ? kEteint : foc ? kBlanc : kTexte;
        const float xl = a.x + bord, xr = b.x - bord;
        if (d.focalisable()) g_zones.push_back({ImVec2(a.x, std::max(ya, a.y)), ImVec2(b.x, std::min(yb, b.y)), &s, bx.desc});
        if (foc && d.g != D_BOUTON && d.g != D_CARTE) {
            c.d->AddRectFilled(ImVec2(a.x + trait, ya), ImVec2(b.x - trait, yb), kFondLigne);
            c.d->AddRectFilled(ImVec2(a.x + trait, ya), ImVec2(a.x + trait + 3 * u, yb), kVert);
        }
        switch (d.g) {
        case D_SECTION:
            texte_milieu(c, c.f.gras, 14 * u, xl, ya + 20 * u, kVert, d.label.c_str());
            c.d->AddLine(ImVec2(xl, ya + 31 * u), ImVec2(xr, ya + 31 * u), kTrait, trait);
            break;
        case D_TITRE: paragraphe(c, c.f.titre, 22 * u, ImVec2(xl, ya + 6 * u), kBlanc, d.label.c_str(), l); break;
        case D_TEXTE: paragraphe(c, c.f.texte, 16 * u, ImVec2(xl, ya + 4 * u), couleur_ton(d.ton), d.label.c_str(), l); break;
        case D_OCCUPE:
            roue(c, ImVec2(xl + 9 * u, ym), 8 * u);
            texte_milieu(c, c.f.texte, 16 * u, xl + 26 * u, ym, kTexte, d.label.c_str());
            break;
        case D_LISTE_VIDE: texte_milieu(c, c.f.texte, 16 * u, xl, ym, kGris, d.label.c_str()); break;
        case D_IMAGE:
        case D_TOILE:
        case D_ESPACE: break;
        case D_PROGRES: {
            texte_milieu(c, c.f.texte, 16 * u, xl, ym, kTexte, d.label.c_str());
            const float x1 = xr - 70 * u, x0 = x1 - 220 * u, ep = 4 * u;
            if (d.part < 0) {
                roue(c, ImVec2(x1 - 10 * u, ym), 8 * u);
            } else {
                c.d->AddRectFilled(ImVec2(x0, ym - ep), ImVec2(x1, ym + ep), alpha(kVertFonce, 0.45f), ep);
                c.d->AddRectFilled(ImVec2(x0, ym - ep), ImVec2(x0 + (x1 - x0) * std::clamp(d.part, 0.0f, 1.0f), ym + ep),
                                   d.ton ? couleur_ton(d.ton) : kVert, ep);
            }
            texte_milieu_droite(c, c.f.gras, 15 * u, xr, ym, kVertPale, d.valeur.c_str());
            break;
        }
        case D_DOCUMENT: {
            float yy = ya;
            for (const Bloc& bl : blocs_de(doc_de(s, d.id))) {
                const bool titre = bl.genre == 1;
                const float bpx = titre ? 19 * u : 15 * u, dx = bl.genre == 2 ? 18 * u : 0;
                if (bl.genre == 2) c.d->AddCircleFilled(ImVec2(xl + 6 * u, yy + bpx * 0.6f), 2.5f * u, kVertPale);
                yy += paragraphe(c, titre ? c.f.titre : c.f.texte, bpx, ImVec2(xl + dx, yy), titre ? kVert : kTexte, bl.t.c_str(), l - dx) + 10 * u;
            }
            break;
        }
        case D_BOUTON: {
            const float bw = std::min(l, taille_de(c.f.gras, px, d.label.c_str()).x + 48 * u);
            const ImVec2 p0(xl, ya + 6 * u), p1(xl + bw, yb - 6 * u);
            const ImU32 fond = d.style == SAR_UI_BUTTON_PRIMARY ? kVertFonce : d.style == SAR_UI_BUTTON_DANGER ? rvb(0x7A1F1F) : rvb(0x0C1F14);
            c.d->AddRectFilled(p0, p1, d.inerte ? alpha(fond, 0.4f) : fond, 5 * u);
            c.d->AddRect(p0, p1, foc ? kVert : kTrait, 5 * u, 0, foc ? 2 * trait : trait);
            texte_milieu_centre(c, c.f.gras, px, (p0.x + p1.x) * 0.5f, ym, texte_col, d.label.c_str());
            break;
        }
        case D_CARTE: {
            const ImVec2 p0(xl, ya + 4 * u), p1(xr, yb - 6 * u);
            c.d->AddRectFilled(p0, p1, rvb(0x0A1A11), 6 * u);
            c.d->AddRectFilled(p0, ImVec2(p0.x + 4 * u, p1.y), d.ton ? couleur_ton(d.ton) : kVertFonce, 2 * u);
            c.d->AddRect(p0, p1, foc ? kVert : kTrait, 6 * u, 0, foc ? 2 * trait : trait);
            texte_milieu(c, c.f.gras, 17 * u, p0.x + 16 * u, p0.y + 17 * u, texte_col, d.label.c_str());
            if (!d.sous.empty()) paragraphe(c, c.f.texte, 14 * u, ImVec2(p0.x + 16 * u, p0.y + 30 * u), kTexte, d.sous.c_str(), l - 28 * u);
            break;
        }
        case D_ELEMENT: {
            const float yt = d.sous.empty() ? ym : ya + 20 * u;
            texte_milieu(c, c.f.texte, px, xl, yt, texte_col, d.label.c_str());
            if (!d.sous.empty()) texte_milieu(c, c.f.texte, 14 * u, xl, ya + 42 * u, kGris, d.sous.c_str());
            float x = xr;
            for (int k = (int)d.noms.size() - 1; k >= 0; k--) {   // ses actions, à droite
                const bool sel = foc && s.etat.sous_focus == k + 1;
                const float w = taille_de(c.f.gras, 14 * u, d.noms[k].c_str()).x + 18 * u;
                const ImVec2 p0(x - w, ym - 13 * u), p1(x, ym + 13 * u);
                c.d->AddRectFilled(p0, p1, sel ? kVertFonce : rvb(0x0C1F14), 4 * u);
                c.d->AddRect(p0, p1, sel ? kVert : kTrait, 4 * u, 0, trait);
                texte_milieu_centre(c, c.f.gras, 14 * u, (p0.x + p1.x) * 0.5f, ym, sel ? kBlanc : kVertPale, d.noms[k].c_str());
                x -= w + 8 * u;
            }
            if (!d.detail.empty())
                texte_milieu_droite(c, c.f.gras, 15 * u, x - 6 * u, yt, d.ton == SAR_UI_TONE_DIM ? kGris : d.ton ? couleur_ton(d.ton) : kVertPale,
                                    d.detail.c_str());
            if (d.badge > 0 || d.badge == SAR_UI_BADGE_DOT) {
                const float bx0 = xl + taille_de(c.f.texte, px, d.label.c_str()).x + 10 * u;
                if (d.badge > 0) {
                    const std::string n = d.badge > 99 ? "99+" : std::to_string(d.badge);
                    const float w = std::max(20 * u, taille_de(c.f.gras, 12 * u, n.c_str()).x + 10 * u);
                    c.d->AddRectFilled(ImVec2(bx0, yt - 9 * u), ImVec2(bx0 + w, yt + 9 * u), kVert, 9 * u);
                    texte_milieu_centre(c, c.f.gras, 12 * u, bx0 + w * 0.5f, yt, kEncre, n.c_str());
                } else {
                    c.d->AddCircleFilled(ImVec2(bx0 + 4 * u, yt), 4 * u, kVert);
                }
            }
            if (d.drapeaux & SAR_UI_BUSY) roue(c, ImVec2(xl - 12 * u, yt), 6 * u);
            break;
        }
        default: {   // les lignes : le nom à gauche, la valeur à droite
            texte_milieu(c, c.f.texte, px, xl, ym, texte_col, d.label.c_str());
            const ImU32 vcol = d.inerte ? kEteint : foc ? kVert : kVertPale;
            const float fl = 16 * u;
            if (d.g == D_BASCULE) {
                const float w = 40 * u, hh = 20 * u, x1 = xr, x0 = x1 - w;
                c.d->AddRectFilled(ImVec2(x0, ym - hh * 0.5f), ImVec2(x1, ym + hh * 0.5f), d.courant ? kVertFonce : rvb(0x1C2A22), hh * 0.5f);
                c.d->AddCircleFilled(ImVec2(d.courant ? x1 - hh * 0.5f : x0 + hh * 0.5f, ym), hh * 0.38f, d.courant ? kBlanc : kGris);
            } else if (d.g == D_PLAGE) {
                const float nombre = 70 * u, piste = 190 * u, x1 = xr - nombre, x0 = x1 - piste, ep = 3 * u;
                c.d->AddRectFilled(ImVec2(x0, ym - ep), ImVec2(x1, ym + ep), alpha(kVertFonce, 0.45f), ep);
                c.d->AddRectFilled(ImVec2(x0, ym - ep), ImVec2(x0 + piste * d.part, ym + ep), foc ? kVert : kVertFonce, ep);
                c.d->AddCircleFilled(ImVec2(x0 + piste * d.part, ym), 7 * u, foc ? kBlanc : kVertPale);
                texte_milieu_droite(c, c.f.gras, px, xr, ym, vcol, d.valeur.c_str());
            } else if (d.g == D_SAISIE) {
                const bool ecrit = foc && g_saisie;
                std::string t = ecrit ? g_saisie_tampon : d.valeur;
                if (d.drapeaux & SAR_INPUT_PASSWORD) {
                    std::string p;
                    for (unsigned char ch_ : t)
                        if ((ch_ & 0xC0) != 0x80) p += "\xE2\x80\xA2";   // •
                    t = p;
                }
                const bool indice = t.empty() && !ecrit;
                if (indice) t = d.sous;
                const float w = std::min(l * 0.5f, 300 * u), x0 = xr - w;
                c.d->AddRectFilled(ImVec2(x0, ym - 14 * u), ImVec2(xr, ym + 14 * u), rvb(0x020503), 4 * u);
                c.d->AddRect(ImVec2(x0, ym - 14 * u), ImVec2(xr, ym + 14 * u), ecrit ? kVert : kTrait, 4 * u, 0, trait);
                c.d->PushClipRect(ImVec2(x0 + 6 * u, ym - 14 * u), ImVec2(xr - 6 * u, ym + 14 * u), true);
                const float tw = taille_de(c.f.texte, 16 * u, t.c_str()).x;
                const float tx0 = std::min(x0 + 8 * u, xr - 12 * u - tw);
                texte_milieu(c, c.f.texte, 16 * u, tx0, ym, indice ? kGris : kBlanc, t.c_str());
                if (ecrit && std::fmod(ImGui::GetTime(), 1.0) < 0.6)
                    c.d->AddLine(ImVec2(tx0 + tw + 2 * u, ym - 9 * u), ImVec2(tx0 + tw + 2 * u, ym + 9 * u), kVert, trait);
                c.d->PopClipRect();
            } else {   // choix, action
                const bool fleches = foc && d.g == D_CHOIX;
                const float place = l * 0.5f;
                const float vpx = taille_qui_tient(c.f.gras, px, 11 * u, u, place, d.valeur.c_str());
                const float tw = taille_de(c.f.gras, vpx, d.valeur.c_str()).x;
                const float tx0 = xr - fl - tw;
                texte_milieu(c, c.f.gras, vpx, tx0, ym, vcol, d.valeur.c_str());
                if (fleches) {
                    triangle(c, ImVec2(xr - 5 * u, ym), 10 * u, 1, kVert);
                    triangle(c, ImVec2(tx0 - fl + 5 * u, ym), 10 * u, 0, kVert);
                } else if (d.g == D_ACTION) {
                    triangle(c, ImVec2(xr - 5 * u, ym), 10 * u, 1, foc ? kVert : kGris);
                }
            }
            break;
        }
        }
    }
    c.d->PopClipRect();
    if (total > vue) {   // ascenseur
        const float hb = vue * vue / total, yb0 = a.y + 4 * u + (vue - hb) * (s.etat.defil / std::max(1.0f, total - vue));
        c.d->AddRectFilled(ImVec2(b.x - 5 * u, yb0), ImVec2(b.x - 2 * u, yb0 + hb), alpha(kVert, 0.55f), 2 * u);
    }
}

// une surface avec sa barre latérale (page SIDEBAR_CONTENT) ou seule
void dessiner_surface(Ctx& c, Surface& s, ImVec2 a, ImVec2 b, std::string* aide) {
    if (s.nav_ids.empty() || s.present != SAR_UI_PRESENT_PAGE) {
        dessiner_descs(c, s, a, b, aide, true);
        return;
    }
    const float u = c.s, lb = std::min(240 * u, (b.x - a.x) * 0.32f), hl = 38 * u;
    for (int k = 0; k < (int)s.nav_ids.size(); k++) {
        const float ya = a.y + 4 * u + k * hl, yb = ya + hl;
        if (yb > b.y) break;
        const bool choisie = s.nav_ids[k] == s.etat.nav, foc = choisie && s.etat.dans_nav;
        if (choisie) c.d->AddRectFilled(ImVec2(a.x, ya), ImVec2(a.x + lb, yb), foc ? kFondLigne : rvb(0x3CFF7A, 12));
        if (foc) c.d->AddRectFilled(ImVec2(a.x, ya), ImVec2(a.x + 3 * u, yb), kVert);
        texte_milieu(c, c.f.texte, 17 * u, a.x + 16 * u, (ya + yb) * 0.5f, choisie ? kVert : kTexte, s.nav_labels[k].c_str());
        g_zones.push_back({ImVec2(a.x, ya), ImVec2(a.x + lb, yb), &s, -1, k});
    }
    c.d->AddLine(ImVec2(a.x + lb, a.y), ImVec2(a.x + lb, b.y), kTrait, std::max(1.0f, u));
    dessiner_descs(c, s, ImVec2(a.x + lb, a.y), b, s.etat.dans_nav ? nullptr : aide, !s.etat.dans_nav);
}

// ---- entrées dans une surface ; faux : Retour sans rien à défaire (la surface se ferme)
bool agir_surface(Surface& s, menu::mods::Act a) {
    using menu::mods::Act;
    if (g_saisie) {
        const int f = index_focus(s);
        if (a == Act::VALIDER && f >= 0) {
            Desc& d = s.descs[f];
            int n = 0;
            for (unsigned char ch_ : g_saisie_tampon) n += (ch_ & 0xC0) != 0x80;
            if (n >= d.badge) {   // min_chars
                Valeur v;
                v.s = g_saisie_tampon;
                changer(s, d, v);
                g_saisie = false;
            }
        } else if (a == Act::RETOUR) {
            g_saisie = false;
        }
        return true;
    }
    if (s.etat.question) {   // la question d'un build
        const int n = (int)s.etat.q_reponses.size() + 1;
        switch (a) {
        case Act::HAUT:
        case Act::GAUCHE: s.etat.q_choix = (s.etat.q_choix + n - 1) % n; break;
        case Act::BAS:
        case Act::DROITE: s.etat.q_choix = (s.etat.q_choix + 1) % n; break;
        case Act::VALIDER:
            s.etat.reponses[s.etat.q_id] = s.etat.q_choix < n - 1 ? 1 + s.etat.q_choix : -1;
            s.etat.question = false;
            g_change = true;
            break;
        case Act::RETOUR:
            s.etat.reponses[s.etat.q_id] = -1;
            s.etat.question = false;
            g_change = true;
            break;
        }
        return true;
    }
    const bool nav = !s.nav_ids.empty() && s.present == SAR_UI_PRESENT_PAGE;
    if (nav && s.etat.dans_nav) {
        int k = (int)(std::find(s.nav_ids.begin(), s.nav_ids.end(), s.etat.nav) - s.nav_ids.begin());
        switch (a) {
        case Act::HAUT:
        case Act::BAS:
            k = std::clamp(k + (a == Act::BAS ? 1 : -1), 0, (int)s.nav_ids.size() - 1);
            if (s.nav_ids[k] != s.etat.nav) {
                s.etat.nav = s.nav_ids[k];
                s.etat.focus.clear();
                s.etat.defil = 0;
            }
            return true;
        case Act::DROITE:
        case Act::VALIDER:
            if (!focalisables(s).empty()) s.etat.dans_nav = false;
            return true;
        case Act::GAUCHE: return true;
        case Act::RETOUR: return false;
        }
    }
    const int f = index_focus(s);
    Desc* d = f >= 0 ? &s.descs[f] : nullptr;
    switch (a) {
    case Act::HAUT:
    case Act::BAS: deplacer_focus(s, a == Act::BAS ? 1 : -1); return true;
    case Act::GAUCHE:
    case Act::DROITE: {
        const int sens = a == Act::DROITE ? 1 : -1;
        if (d && (d->g == D_CHOIX || d->g == D_PLAGE || d->g == D_BASCULE)) {
            if (d->g != D_BASCULE || (d->courant != 0) != (sens > 0)) valider(s, *d, sens);
        } else if (d && d->g == D_ELEMENT && !d->noms.empty()) {
            s.etat.sous_focus = std::clamp(s.etat.sous_focus + sens, 0, (int)d->noms.size());
        } else if (nav && a == Act::GAUCHE) {
            s.etat.dans_nav = true;
        }
        return true;
    }
    case Act::VALIDER:
        if (d) valider(s, *d, 1);
        return true;
    case Act::RETOUR:
        if (nav) {
            s.etat.dans_nav = true;
            return true;
        }
        return false;
    }
    return true;
}

// la question à dessiner (d'un build ou de la file) : un cadre au milieu, au-dessus de tout
void dessiner_question(Ctx& c, const std::string& titre, const std::string& texte, const std::vector<std::string>& reponses,
                       uint32_t style, int choix) {
    const float u = c.s, w = std::min(c.w - 40 * u, 560 * u), bord = 24 * u, l = w - 2 * bord;
    const float ht = paragraphe(c, c.f.texte, 16 * u, ImVec2(0, 0), 0, texte.c_str(), l, false);
    const int n = (int)reponses.size() + 1;
    const float hb = 40 * u, h = 64 * u + ht + 16 * u + n * (hb + 8 * u) + 12 * u;
    c.d->AddRectFilled(ImVec2(0, 0), ImVec2(c.w, c.h), kVoile);
    const ImVec2 a((c.w - w) * 0.5f, (c.h - h) * 0.5f), b(a.x + w, a.y + h);
    ombre(c, a, b, 24 * u, 0.9f);
    c.d->AddRectFilled(a, b, kFond, 6 * u);
    c.d->AddRect(a, b, kTrait, 6 * u, 0, std::max(1.0f, u));
    texte_milieu(c, c.f.titre, 22 * u, a.x + bord, a.y + 32 * u, kVert, titre.c_str());
    float y = a.y + 56 * u;
    y += paragraphe(c, c.f.texte, 16 * u, ImVec2(a.x + bord, y), kTexte, texte.c_str(), l) + 16 * u;
    for (int k = 0; k < n; k++) {
        const bool annuler = k == n - 1, sel = k == choix;
        const std::string t = annuler ? T("Cancel", "Annuler") : reponses[k];
        const ImU32 fond = !annuler && k == 0 && style == SAR_UI_BUTTON_DANGER ? rvb(0x7A1F1F)
                           : !annuler && k == 0 && style == SAR_UI_BUTTON_PRIMARY ? kVertFonce : rvb(0x0C1F14);
        const ImVec2 p0(a.x + bord, y), p1(b.x - bord, y + hb);
        c.d->AddRectFilled(p0, p1, fond, 5 * u);
        c.d->AddRect(p0, p1, sel ? kVert : kTrait, 5 * u, 0, sel ? 2 * u : std::max(1.0f, u));
        texte_milieu_centre(c, c.f.gras, 17 * u, (p0.x + p1.x) * 0.5f, y + hb * 0.5f, sel ? kBlanc : kTexte, t.c_str());
        g_zones.push_back({p0, p1, nullptr, -100 - k});
        y += hb + 8 * u;
    }
}

// ---- notifications
bool notification_vivante(NotifR& n, Horloge::time_point t) {
    if (!n.montree) n.montree = true, n.debut = t;
    return std::chrono::duration<double>(t - n.debut).count() < n.secondes;
}
struct ZoneNotif {
    ImVec2 a, b;
    size_t i;
};
std::vector<ZoneNotif> g_zones_notifs;
void dessiner_notifications(Ctx& c) {
    std::vector<NotifR> v;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        const auto t = Horloge::now();
        for (auto it = g_notifs.begin(); it != g_notifs.end();)
            if (!notification_vivante(*it, t)) it = g_notifs.erase(it);
            else ++it;
        v.assign(g_notifs.begin(), g_notifs.end());
    }
    g_zones_notifs.clear();
    const float u = c.s, w = std::min(360 * u, c.w * 0.4f), m = 14 * u, l = w - 32 * u;
    float y = m + (settings().show_fps ? 34 * u : 0);
    for (size_t i = v.size(); i-- > 0;) {   // la plus récente en haut
        const NotifR& n = v[i];
        const float ht = n.texte.empty() ? 0 : paragraphe(c, c.f.texte, 14 * u, ImVec2(0, 0), 0, n.texte.c_str(), l, false) + 4 * u;
        const float h = 34 * u + ht + 8 * u;
        const ImVec2 a(c.w - m - w, y), b(c.w - m, y + h);
        c.d->AddRectFilled(a, b, rvb(0x030604, 225), 6 * u);
        c.d->AddRectFilled(a, ImVec2(a.x + 4 * u, b.y), n.ton ? couleur_ton(n.ton) : kVert, 2 * u);
        texte_milieu(c, c.f.gras, 16 * u, a.x + 16 * u, a.y + 18 * u, kBlanc, n.titre.c_str());
        if (!n.texte.empty()) paragraphe(c, c.f.texte, 14 * u, ImVec2(a.x + 16 * u, a.y + 32 * u), kTexte, n.texte.c_str(), l);
        if (!n.page.empty() || n.activer) texte_milieu_droite(c, c.f.texte, 12 * u, b.x - 10 * u, a.y + 18 * u, kGris, "F2");
        g_zones_notifs.push_back({a, b, i});
        y += h + 8 * u;
        if (y > c.h * 0.6f) break;
    }
}
// presse la notification numéro i (dans l'ordre de g_notifs) : elle s'en va, sa page s'ouvre, puis activate
bool presser(size_t i) {
    NotifR n;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (i >= g_notifs.size()) return false;
        if (g_notifs[i].page.empty() && !g_notifs[i].activer) return false;
        n = g_notifs[i];
        g_notifs.erase(g_notifs.begin() + (long)i);
    }
    if (!n.page.empty()) {
        std::lock_guard<std::mutex> lk(g_mx);
        g_ouvertures.push_back({n.g, n.page});
    }
    if (n.activer) n.activer(n.user);
    return true;
}

// ---- demandes des greffons (open, popup) traitées sur le fil qui présente
void traiter_demandes() {
    std::vector<std::pair<int, std::string>> ouv, surg;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        ouv.swap(g_ouvertures);
        surg.swap(g_surgissantes);
    }
    for (auto& [g, page] : surg) {
        if (page.empty()) {
            if (g_surg && g_surg->g == g) g_surg.reset(), g_surg_seule = false;
            continue;
        }
        g_surg = std::make_unique<Surface>(surface_page(g, page));
        g_surg->present = SAR_UI_PRESENT_POPUP;
        g_surg_seule = !menu::ouvert();
        g_saisie = false;
    }
    for (auto& [g, page] : ouv) {
        if (page.empty()) {   // retour : le tiroir ou la page du dessus
            if (g_surg) g_surg.reset(), g_surg_seule = false;
            else if (g_pile.size() > 1) g_pile.pop_back();
            continue;
        }
        if (page.compare(0, 5, "core:") == 0) {
            if (page == "core:mods") menu::mods::ouvrir_onglet(-1);
            continue;
        }
        if (!menu::ouvert()) {   // menu fermé : la page vient en fenêtre surgissante
            g_surg = std::make_unique<Surface>(surface_page(g, page));
            g_surg->present = SAR_UI_PRESENT_POPUP;
            g_surg_seule = true;
            continue;
        }
        ouvrir_page_de(g, page);
    }
}

// la question de la file en cours : (greffon, titre…) copiés ; faux s'il n'y en a pas
bool question_file(QuestionR* q) {
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_questions.empty()) return false;
    *q = g_questions.front();
    return true;
}
void repondre_file(int choix) {
    QuestionR q;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (g_questions.empty()) return;
        q = g_questions.front();
        g_questions.pop_front();
    }
    g_q_choix = 0;
    g_q_actif = false;
    if (q.repondre) q.repondre(q.user, q.id.c_str(), choix);
}

}  // namespace

// ======================================================================== interface pour plugin.cpp
const void* ui_extension(int g, const char* nom, uint32_t version) {
    if (!nom || strcmp(nom, SAR_UI_EXT_NAME) || version != SAR_UI_VERSION || g < 0 || g >= kMax) return nullptr;
    std::lock_guard<std::mutex> lk(g_mx);
    Greffe& gr = g_gr[g];
    if (gr.ferme) return nullptr;
    if (!gr.ui) {
        remplir_table(g);
        gr.ui = true;
    }
    return &gr.api;
}
void ui_oublier(int g) {
    if (g < 0 || g >= kMax) return;
    std::lock_guard<std::mutex> lk(g_mx);
    Greffe& gr = g_gr[g];
    gr.ferme = true;
    gr.pages.clear();
    gr.navs.clear();
    gr.documents.clear();
    for (auto it = g_onglets.begin(); it != g_onglets.end();)
        if (it->first.first == g) it = g_onglets.erase(it);
        else ++it;
    g_notifs.erase(std::remove_if(g_notifs.begin(), g_notifs.end(), [g](const NotifR& n) { return n.g == g; }), g_notifs.end());
    g_questions.erase(std::remove_if(g_questions.begin(), g_questions.end(), [g](const QuestionR& q) { return q.g == g; }), g_questions.end());
}
void ui_fermer_tout() {
    std::vector<std::pair<void (*)(void*), void*>> rappels;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        for (int g = 0; g < kMax; g++) {
            Greffe& gr = g_gr[g];
            if (gr.ui && !gr.ferme && gr.a_la_fermeture) rappels.push_back({gr.a_la_fermeture, gr.fermeture_user});
            gr.a_la_fermeture = nullptr;
            gr.ferme = gr.ui ? true : gr.ferme;
        }
    }
    for (auto& [f, u] : rappels) f(u);
}

// ======================================================================== interface pour menu.cpp
namespace menu {
namespace mods {

int nb_onglets() {
    std::lock_guard<std::mutex> lk(g_mx);
    return (int)onglets_tries().size();
}
std::string titre_onglet(int k) {
    if (k < 0) return T("Mods", "Mods");
    OngletR o;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        const auto v = onglets_tries();
        if (k >= (int)v.size()) return "";
        o = v[k];
    }
    return titre_de(o.g, o.titre, o.titre_cle);
}
int badge_onglet(int k) {
    std::lock_guard<std::mutex> lk(g_mx);
    const auto v = onglets_tries();
    return k >= 0 && k < (int)v.size() ? v[k].badge : 0;
}
void ouvrir_onglet(int k) {
    g_pile.clear();
    g_saisie = false;
    g_onglet = k;
    Surface s;
    if (k >= 0) {
        std::lock_guard<std::mutex> lk(g_mx);
        const auto v = onglets_tries();
        if (k < (int)v.size()) {
            s.g = v[k].g;
            if (!v[k].page.empty()) s.page = v[k].page;
            else s.onglet = v[k].id;
        }
    }
    g_pile.push_back(std::move(s));
}
bool agir(Act a) {
    if (g_pile.empty()) ouvrir_onglet(g_onglet);
    Surface& s = g_pile.back();
    if (agir_surface(s, a)) return true;
    if (g_pile.size() > 1) {   // Retour : la page d'avant
        g_pile.pop_back();
        return true;
    }
    return false;
}
bool a_valeur(Act) {
    const Surface* s = g_pile.empty() ? nullptr : &g_pile.back();
    if (!s || s->etat.dans_nav) return false;
    const int f = index_focus(*s);
    if (f < 0) return false;
    const Genre g = s->descs[f].g;
    return g == D_CHOIX || g == D_PLAGE || g == D_BASCULE || (g == D_ELEMENT && !s->descs[f].noms.empty());
}
void dessiner_contenu(Ctx& c, ImVec2 a, ImVec2 b, std::string* aide, std::string* titre_page) {
    traiter_demandes();
    if (g_pile.empty()) ouvrir_onglet(g_onglet);
    g_zones.clear();
    Surface& s = g_pile.back();
    rafraichir(s);
    if (titre_page) *titre_page = g_pile.size() > 1 ? s.titre : "";
    dessiner_surface(c, s, a, b, aide);
}
bool saisie() { return g_saisie; }
void caractere(uint32_t cp) {
    if (!g_saisie) return;
    Surface* s = surface_active();
    if (!s) return;
    const int f = index_focus(*s);
    if (f < 0) return;
    const Desc& d = s->descs[f];
    if (cp == 8) {   // retour arrière : le dernier caractère entier
        while (!g_saisie_tampon.empty() && ((unsigned char)g_saisie_tampon.back() & 0xC0) == 0x80) g_saisie_tampon.pop_back();
        if (!g_saisie_tampon.empty()) g_saisie_tampon.pop_back();
        return;
    }
    if (cp < 0x20 || cp == 0x7F) return;
    if ((d.drapeaux & SAR_INPUT_DIGITS) && !(cp >= '0' && cp <= '9')) return;
    if ((d.drapeaux & SAR_INPUT_CODE) && cp >= 'a' && cp <= 'z') cp -= 32;
    if ((d.drapeaux & SAR_INPUT_CODE) && !((cp >= 'A' && cp <= 'Z') || (cp >= '0' && cp <= '9'))) return;
    if ((d.drapeaux & SAR_INPUT_NAME) && !((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9') || cp == '_' || cp == '-'))
        return;
    int n = 0;
    for (unsigned char ch_ : g_saisie_tampon) n += (ch_ & 0xC0) != 0x80;
    if (n >= d.courant) return;   // max_chars, ou la place du tampon
    char u8[5] = {};
    if (cp < 0x80) u8[0] = (char)cp;
    else if (cp < 0x800) u8[0] = (char)(0xC0 | cp >> 6), u8[1] = (char)(0x80 | (cp & 63));
    else if (cp < 0x10000) u8[0] = (char)(0xE0 | cp >> 12), u8[1] = (char)(0x80 | ((cp >> 6) & 63)), u8[2] = (char)(0x80 | (cp & 63));
    else u8[0] = (char)(0xF0 | cp >> 18), u8[1] = (char)(0x80 | ((cp >> 12) & 63)), u8[2] = (char)(0x80 | ((cp >> 6) & 63)), u8[3] = (char)(0x80 | (cp & 63));
    if (g_saisie_tampon.size() + strlen(u8) > 255) return;
    g_saisie_tampon += u8;
}
void survol(float x, float y) {
    if (g_saisie) return;
    for (const Zone& z : g_zones)
        if (z.s && x >= z.a.x && x < z.b.x && y >= z.a.y && y < z.b.y) {
            if (z.desc >= 0 && z.desc < (int)z.s->descs.size()) {
                if (z.s->etat.focus != z.s->descs[z.desc].id) z.s->etat.sous_focus = 0;
                z.s->etat.focus = z.s->descs[z.desc].id;
                z.s->etat.dans_nav = false;
            }
            return;
        }
}
bool clic(float x, float y) {
    for (const Zone& z : g_zones)
        if (z.s && x >= z.a.x && x < z.b.x && y >= z.a.y && y < z.b.y) {
            Surface& s = *z.s;
            g_saisie = false;
            if (z.desc == -1) {   // une entrée de la barre latérale
                if (z.nav >= 0 && z.nav < (int)s.nav_ids.size() && s.etat.nav != s.nav_ids[z.nav]) {
                    s.etat.nav = s.nav_ids[z.nav];
                    s.etat.focus.clear();
                    s.etat.defil = 0;
                }
                s.etat.dans_nav = true;
                return true;
            }
            if (z.desc < 0 || z.desc >= (int)s.descs.size()) return true;
            Desc& d = s.descs[z.desc];
            s.etat.focus = d.id;
            s.etat.dans_nav = false;
            if (d.g == D_PLAGE) {   // la piste : la valeur sous le curseur
                const float k = std::clamp((x - (z.b.x - 22 * (z.b.y - z.a.y) / 40 - 70 * (z.b.y - z.a.y) / 40 - 190 * (z.b.y - z.a.y) / 40)) /
                                               std::max(1.0f, 190 * (z.b.y - z.a.y) / 40),
                                           0.0f, 1.0f);
                Valeur v;
                v.d = std::clamp(d.lo + std::round(k * (d.hi - d.lo) / d.pas) * d.pas, d.lo, d.hi);
                changer(s, d, v);
            } else if (d.g == D_CHOIX) {   // moitié gauche : avant ; droite : après
                valider(s, d, x < (z.a.x + z.b.x) * 0.5f + (z.b.x - z.a.x) * 0.25f ? -1 : 1);
            } else {
                valider(s, d, 1);
            }
            return true;
        }
    return false;
}
void molette(int crans) {
    Surface* s = surface_active();
    if (s) s->etat.defil -= crans * 60.0f;
}

bool modal() {
    if (g_surg) return true;
    for (const Surface& s : g_pile)
        if (s.etat.question) return true;
    QuestionR q;
    return question_file(&q);
}
void agir_modal(Act a) {
    QuestionR q;
    if (question_file(&q)) {   // la file des questions passe d'abord
        const int n = (int)q.reponses.size() + 1;
        if (!g_q_actif) g_q_actif = true, g_q_choix = n - 1;
        switch (a) {
        case HAUT:
        case GAUCHE: g_q_choix = (g_q_choix + n - 1) % n; break;
        case BAS:
        case DROITE: g_q_choix = (g_q_choix + 1) % n; break;
        case VALIDER: repondre_file(g_q_choix < n - 1 ? g_q_choix : -1); break;
        case RETOUR: repondre_file(-1); break;
        }
        return;
    }
    if (g_surg) {
        if (!agir_surface(*g_surg, a)) {
            g_surg.reset();
            g_surg_seule = false;
        }
        return;
    }
    if (!g_pile.empty()) agir_surface(g_pile.back(), a);
}
bool clic_modal(float x, float y) {
    for (const Zone& z : g_zones)
        if (z.desc <= -100 && x >= z.a.x && x < z.b.x && y >= z.a.y && y < z.b.y) {
            const int k = -100 - z.desc;
            QuestionR q;
            if (question_file(&q)) {
                repondre_file(k < (int)q.reponses.size() ? k : -1);
                return true;
            }
            for (Surface& s : g_pile)
                if (s.etat.question) {
                    s.etat.reponses[s.etat.q_id] = k < (int)s.etat.q_reponses.size() ? 1 + k : -1;
                    s.etat.question = false;
                    g_change = true;
                    return true;
                }
            return true;
        }
    if (g_surg) {
        if (clic(x, y)) return true;
        return true;
    }
    return false;
}
bool surgissante_seule() { return g_surg && g_surg_seule; }
bool a_dessiner() {
    traiter_demandes();
    if (g_surg) return true;
    std::lock_guard<std::mutex> lk(g_mx);
    return !g_notifs.empty() || !g_questions.empty();
}
void dessiner_dessus(Ctx& c, bool menu_ouvert) {
    if (!menu_ouvert) g_zones.clear();
    if (g_surg) {   // fenêtre surgissante (ou tiroir) : un cadre au milieu, ou à droite pour un tiroir
        Surface& s = *g_surg;
        rafraichir(s);
        const float u = c.s;
        const bool tiroir = s.present == SAR_UI_PRESENT_DRAWER;
        const float w = tiroir ? std::min(c.w * 0.45f, 507 * u) : std::min(c.w - 40 * u, 480 * u);
        float hc = 0;
        for (const Desc& d : s.descs) hc += hauteur(c, s, d, w - 44 * u);
        const float hmax = tiroir ? c.h : c.h * 0.85f, hh = 56 * u, hi = 44 * u, haide = 0;
        const float h = tiroir ? c.h : std::min(hmax, hh + hc + 16 * u + hi + haide);
        const ImVec2 a(tiroir ? c.w - w : (c.w - w) * 0.5f, tiroir ? 0 : (c.h - h) * 0.5f), b(a.x + w, a.y + h);
        c.d->AddRectFilled(ImVec2(0, 0), ImVec2(c.w, c.h), kVoile);
        ombre(c, a, b, 24 * u, 0.9f);
        c.d->AddRectFilled(a, b, kFond, tiroir ? 0 : 6 * u);
        c.d->AddRect(a, b, kTrait, tiroir ? 0 : 6 * u, 0, std::max(1.0f, u));
        texte_milieu(c, c.f.titre, 22 * u, a.x + 22 * u, a.y + hh * 0.5f, kVert, s.titre.c_str());
        if (!s.sous.empty()) texte_milieu_droite(c, c.f.texte, 14 * u, b.x - 22 * u, a.y + hh * 0.5f, kGris, s.sous.c_str());
        c.d->AddLine(ImVec2(a.x, a.y + hh), ImVec2(b.x, a.y + hh), kTrait, std::max(1.0f, u));
        std::string aide;
        dessiner_descs(c, s, ImVec2(a.x, a.y + hh + 4 * u), ImVec2(b.x, b.y - hi), &aide, true);
        c.d->AddLine(ImVec2(a.x, b.y - hi), ImVec2(b.x, b.y - hi), kTrait, std::max(1.0f, u));
        const Invite in[] = {{kValider, T("OK", "OK"), "Enter"}, {kRetour, T("Back", "Retour"), "Esc"}};
        const float ipx = 14 * u, iw = invites(c, ImVec2(0, 0), in, 2, ipx, false);
        invites(c, ImVec2(b.x - 22 * u - iw, b.y - hi + (hi - ipx - 10 * u) * 0.5f), in, 2, ipx, true);
        if (!aide.empty()) texte_milieu(c, c.f.texte, 13 * u, a.x + 22 * u, b.y - hi * 0.5f, kGris, aide.c_str());
        if (s.etat.question) dessiner_question(c, s.etat.q_titre, s.etat.q_texte, s.etat.q_reponses, s.etat.q_style, s.etat.q_choix);
    }
    for (Surface& s : g_pile)   // la question d'une page du menu
        if (s.etat.question && menu_ouvert) dessiner_question(c, s.etat.q_titre, s.etat.q_texte, s.etat.q_reponses, s.etat.q_style, s.etat.q_choix);
    QuestionR q;
    if (question_file(&q) && (menu_ouvert || g_surg)) {
        const int n = (int)q.reponses.size() + 1;
        if (!g_q_actif) g_q_actif = true, g_q_choix = n - 1;
        dessiner_question(c, q.titre, q.texte, q.reponses, q.style, g_q_choix);
    }
    dessiner_notifications(c);
}
bool presser_notification() {
    size_t n;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        n = g_notifs.size();
    }
    for (size_t i = n; i-- > 0;)
        if (presser(i)) return true;
    return false;
}
bool clic_notification(float x, float y) {
    for (const ZoneNotif& z : g_zones_notifs)
        if (x >= z.a.x && x < z.b.x && y >= z.a.y && y < z.b.y) return presser(z.i), true;
    return false;
}

}  // namespace mods
}  // namespace menu
}  // namespace hos
