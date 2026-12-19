// Our own texts in the European languages. Written for this port; where the game has
// its own word for something (On/Off, presents, notes), that word is used.
#include "language.h"

#include <cstring>
#include <map>
#include <string>

namespace tje {

namespace {

struct Text { const char* en; const char* fr; const char* de; const char* it; const char* es; };

const Text kTexts[] = {
    {"Exit Game", "Quitter le jeu", "Spiel beenden", "Esci dal gioco", "Salir del juego"},
    {"Settings", "Paramètres", "Einstellungen", "Impostazioni", "Ajustes"},
    {"Language", "Langue", "Sprache", "Lingua", "Idioma"},
    {"Add DLC Content", "Ajouter du contenu", "Inhalte hinzufügen", "Aggiungi contenuti", "Añadir contenido"},
    {"%d/%d DLC Installed", "%d/%d DLC installés", "%d/%d DLC installiert", "%d/%d DLC installati", "%d/%d DLC instalados"},
    {"All DLC Installed", "Tous les DLC installés", "Alle DLC installiert", "Tutti i DLC installati", "Todos los DLC instalados"},
    {"Choose DLC Folder", "Choisir le dossier DLC", "DLC-Ordner wählen", "Scegli cartella DLC", "Elegir carpeta DLC"},
    {"Add European Disc", "Ajouter le disque européen", "Europäische Disc hinzufügen", "Aggiungi disco europeo", "Añadir disco europeo"},
    {"Add USA Disc", "Ajouter le disque USA", "US-Disc hinzufügen", "Aggiungi disco USA", "Añadir disco USA"},
    {"Original 4:3", "Original 4:3", "Original 4:3", "Originale 4:3", "Original 4:3"},
    {"Widescreen", "Écran large", "Breitbild", "Schermo panoramico", "Panorámico"},
    {"Stretch", "Étiré", "Gestreckt", "Allargato", "Estirado"},
    {"Sharp Pixels", "Pixels nets", "Scharfe Pixel", "Pixel nitidi", "Píxeles nítidos"},
    {"Match Screen", "Selon l'écran", "Wie Bildschirm", "Come lo schermo", "Según la pantalla"},
    {"Original", "Original", "Original", "Originale", "Original"},
    {"On", "Oui", "Ein", "Sì", "Activado"},
    {"Off", "Non", "Aus", "No", "Desactivado"},
    {"Modern", "Moderne", "Modern", "Moderna", "Moderno"},
    {"Light", "Léger", "Leicht", "Leggero", "Ligero"},
    {"Medium", "Moyen", "Mittel", "Medio", "Medio"},
    {"Strong", "Fort", "Stark", "Forte", "Fuerte"},
    {"Come Back", "Reviennent", "Kommen zurück", "Ritornano", "Regresan"},
    {"Stay Gone", "Ne reviennent pas", "Bleiben weg", "Non tornano", "No regresan"},
    {"Display Mode", "Mode d'affichage", "Anzeigemodus", "Modalità schermo", "Modo de pantalla"},
    {"Render Resolution", "Résolution de rendu", "Render-Auflösung", "Risoluzione di rendering", "Resolución de renderizado"},
    {"Smoothing", "Lissage", "Glättung", "Filtro morbido", "Suavizado"},
    {"Fullscreen", "Plein écran", "Vollbild", "Schermo intero", "Pantalla completa"},
    {"Camera Turn", "Rotation caméra", "Kameradrehung", "Rotazione camera", "Giro de cámara"},
    {"Look Up/Down", "Regard haut/bas", "Blick hoch/runter", "Sguardo su/giù", "Mirar arriba/abajo"},
    {"Volume", "Volume", "Lautstärke", "Volume", "Volumen"},
    {"Shadow Overlap", "Ombres superposées", "Schattenüberlagerung", "Ombre sovrapposte", "Sombras superpuestas"},
    {"Max Bucks", "Argent max.", "Max. Geld", "Denaro max.", "Dinero máx."},
    {"Boogeymen", "Croque-mitaines", "Schwarze Männer", "Uomini neri", "Hombres del saco"},
    {"Ghost Cows", "Vaches fantômes", "Geisterkühe", "Mucche fantasma", "Vacas fantasma"},
    {"Loading Screens", "Écrans de chargement", "Ladebildschirme", "Schermate di caricamento", "Pantallas de carga"},
    {"Full", "Complets", "Vollständig", "Complete", "Completas"},
    {"Infinite Health", "Santé infinie", "Unendlich Gesundheit", "Salute infinita", "Salud infinita"},
    {"Infinite Lives", "Vies infinies", "Unendlich Leben", "Vite infinite", "Vidas infinitas"},
    {"Infinite Money", "Argent infini", "Unendlich Geld", "Denaro infinito", "Dinero infinito"},
    {"Infinite Presents", "Cadeaux infinis", "Unendlich Geschenke", "Regali infiniti", "Regalos infinitos"},
    {"Infinite Notes", "Notes infinies", "Unendlich Noten", "Note infinite", "Notas infinitas"},
    {"Identify Presents", "Identifier les cadeaux", "Geschenke erkennen", "Identifica i regali", "Identificar regalos"},
    {"No Randomizing", "Sans mélange", "Kein Mischen", "Nessun rimescolamento", "Sin mezcla aleatoria"},
    {"No Risky Presents", "Sans cadeaux risqués", "Keine riskanten Geschenke", "Nessun regalo rischioso", "Sin regalos arriesgados"},
    {"Video", "Vidéo", "Video", "Video", "Vídeo"},
    {"Camera Controls", "Commandes caméra", "Kamerasteuerung", "Comandi camera", "Controles de cámara"},
    {"Volume and Shadows", "Volume et ombres", "Lautstärke und Schatten", "Volume e ombre", "Volumen y sombras"},
    {"Gameplay", "Jeu", "Gameplay", "Gioco", "Juego"},
    {"Cheats", "Triches", "Cheats", "Trucchi", "Trucos"},
    {"%s (%d On)", "%s (%d actifs)", "%s (%d aktiv)", "%s (%d attivi)", "%s (%d activos)"},
    {"Custom (%d)", "Personnalisé (%d)", "Eigener Wert (%d)", "Personalizzato (%d)", "Personalizado (%d)"},
    {"Press Start to Continue", "Appuyer sur Start pour continuer", "Start drücken, um fortzufahren", "Premi Start per continuare",
     "Presionar Start para continuar"},
};

// The source is UTF-8; the game's font and text code use one byte a character.
std::string latin1(const char* utf8) {
    std::string out;
    for (const unsigned char* p = (const unsigned char*)utf8; *p; p++) {
        if (*p < 0x80) out += (char)*p;
        else if ((*p & 0xE0) == 0xC0 && p[1]) { out += (char)(((*p & 0x1F) << 6) | (p[1] & 0x3F)); p++; }
        else out += '?';
    }
    return out;
}

}  // namespace

const char* language_name(const char* id) {
    static const char* const names[][2] = {{"us", "English (US)"}, {"british", "English (UK)"}, {"french", "Français"},
                                           {"german", "Deutsch"}, {"italian", "Italiano"}, {"spanish", "Español"}};
    static std::string out[6];
    for (int i = 0; i < 6; i++)
        if (!std::strcmp(id, names[i][0])) {
            if (out[i].empty()) out[i] = latin1(names[i][1]);
            return out[i].c_str();
        }
    return id;
}

const char* tr(const char* english) {
    if (TJE_LANG < 2) return english;
    static std::map<std::string, std::string> table;
    if (table.empty())
        for (const Text& t : kTexts) {
            const char* const by_lang[] = {t.fr, t.de, t.it, t.es};
            table[t.en] = latin1(by_lang[TJE_LANG - 2]);
        }
    const auto it = table.find(english);
    return it == table.end() ? english : it->second.c_str();
}

}  // namespace tje
