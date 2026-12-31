// Vox Studio - points d'entrée de l'interface, appelés par main_win.cpp / main_mac.mm
#pragma once
struct App;
void uiSetup(float dpi, float fontScale);   // après ImGui::CreateContext()
App* appCreate();                           // charge les réglages, démarre la voix
void appTick(App* a);                       // tâches périodiques (avant ImGui::NewFrame)
void appDraw(App* a);                       // dessine l'interface (entre NewFrame et Render)
bool appWantsRelaunch(App* a);              // une mise à jour vient d'être installée
void appPrepareExit(App* a);                // sauvegarde et coupe l'audio
bool appRelaunch(App* a);                   // lance la nouvelle version
void appDestroy(App* a);
