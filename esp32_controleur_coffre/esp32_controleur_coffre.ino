#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <mutex>
#include <cstring>
#include <cstdio>

// --- Ecran LCD I2C ---
constexpr int PIN_I2C_SDA       = 21;
constexpr int PIN_I2C_SCL       = 22;
constexpr uint32_t I2C_CLOCK_HZ = 100000;
constexpr uint8_t ADDR_LCD      = 0x3F;

// --- Servomoteur SG90 et DELs d'etat ---
constexpr int PIN_SERRURE   = 16;
constexpr int PIN_LED_VERTE = 18;
constexpr int PIN_LED_ROUGE = 19;

constexpr uint32_t SERVO_FREQ_HZ   = 50;
constexpr uint8_t  SERVO_RES_BITS  = 16;
constexpr uint8_t  SERVO_LEDC_CH   = 4;
constexpr uint32_t SERVO_DUTY_BARRE   = (600UL  * 65535UL) / 20000UL;
constexpr uint32_t SERVO_DUTY_DEBARRE = (1500UL * 65535UL) / 20000UL;

// --- Capteur de porte ---
constexpr int PIN_CAPTEUR_PORTE        = 23;
constexpr uint8_t CONFIRMATIONS_PORTE  = 3;

// --- Buzzer passif ---
constexpr int PIN_ALERTE = 15;

// --- Clavier matriciel 4x4 ---
constexpr int PINS_COLONNES[4] = {27, 14, 12, 13};
constexpr int PINS_RANGEES[4]  = {32, 33, 25, 26};

const char CLAVIER_TOUCHES[4][4] = {
    {'1', '2', '3', 'A'},
    {'4', '5', '6', 'B'},
    {'7', '8', '9', 'C'},
    {'*', '0', '#', 'D'}
};

constexpr unsigned long DELAI_ANTIREBOND_MS = 20;
constexpr uint8_t MIN_CHIFFRES = 4;
constexpr uint8_t MAX_CHIFFRES = 6;

// --- Serveur BLE ---
constexpr const char* DEVICE_NAME    = "CoffreFort_ESP32";
constexpr const char* SERVICE_UUID   = "df0a1236-f7ce-4f49-8ca1-3677b84b58c0";
constexpr const char* AUTH_REQ_UUID  = "563a715c-d3c5-4817-9e6d-ee6aec89e223";
constexpr const char* AUTH_RESP_UUID = "563a715c-d3c5-4817-9e6d-ee6aec89e222";

// --- Minuteries ---
constexpr unsigned long DELAI_TIMEOUT_BLE_MS            = 5000;
constexpr unsigned long DELAI_VERROU_APRES_FERMETURE_MS = 1500;
constexpr unsigned long DELAI_VERROU_INACTIVITE_MS      = 15000;
constexpr unsigned long DELAI_ALERTE_PORTE_OUVERTE_MS   = 20000;
constexpr unsigned long PERIODE_BIP_ALERTE_MS           = 500;
constexpr unsigned long DUREE_ACCUEIL_OUVERT_MS         = 2000;

// --- Icones LCD ---
constexpr uint8_t ICONE_AUCUNE         = 255;
constexpr uint8_t ICONE_CADENAS_FERME  = 0;
constexpr uint8_t ICONE_CADENAS_OUVERT = 1;

uint8_t iconeCadenasFerme[8] = {
    0b01110,
    0b10001,
    0b10001,
    0b11111,
    0b11011,
    0b11011,
    0b11111,
    0b00000
};

uint8_t iconeCadenasOuvert[8] = {
    0b01110,
    0b10000,
    0b10000,
    0b11111,
    0b11011,
    0b11011,
    0b11111,
    0b00000
};

enum EtatCoffre {
    ETAT_SAISIE_ID,
    ETAT_SAISIE_PIN,
    ETAT_ATTENTE_AUTH,
    ETAT_DEBARRE,
    ETAT_MESSAGE_TEMP
};

std::mutex mutexEtat;
std::mutex mutexI2C;
std::mutex mutexSerrure;

EtatCoffre etatActuel       = ETAT_SAISIE_ID;
EtatCoffre etatApresMessage = ETAT_SAISIE_ID;

char idSaisi[MAX_CHIFFRES + 1]  = "";
char nipSaisi[MAX_CHIFFRES + 1] = "";
uint8_t idLongueur  = 0;
uint8_t nipLongueur = 0;

bool bleConnecte           = false;
bool reponseRecue          = false;
bool reponseAutorisee      = false;
bool authTraitementEnCours = false;
unsigned long tempsDebutAuthMs = 0;

bool porteOuverte             = false;
bool porteAEteOuverte         = false;
bool fermetureDetectee        = false;
bool alertePorteOuverteActive = false;

unsigned long tempsDebarrureMs           = 0;
unsigned long tempsOuverturePorteMs      = 0;
unsigned long tempsFermeturePorteMs      = 0;
unsigned long tempsFinAvertissementPorte = 0;

// --- Buzzer passif ---
enum MotifSon {
    SON_AUCUN,
    SON_TOUCHE,
    SON_SUCCES,
    SON_REFUS,
    SON_ERREUR,
    SON_VERROU
};

struct NoteBuzzer {
    uint16_t freqHz;
    uint16_t dureeMs;
};

constexpr NoteBuzzer NOTES_TOUCHE[] = {{2500, 75}, {0, 0}};
constexpr NoteBuzzer NOTES_SUCCES[] = {{2200, 100}, {0, 40}, {2700, 180}, {0, 0}};
constexpr NoteBuzzer NOTES_REFUS[]  = {{1500, 200}, {0, 75}, {1100, 300}, {0, 0}};
constexpr NoteBuzzer NOTES_ERREUR[] = {{1300, 250}, {0, 0}};
constexpr NoteBuzzer NOTES_VERROU[] = {{2600, 90}, {0, 40}, {1900, 130}, {0, 0}};

MotifSon motifEnCours          = SON_AUCUN;
uint8_t indexNoteBuzzer        = 0;
unsigned long tempsDebutNoteMs = 0;

char msgTempL0[17] = "";
char msgTempL1[17] = "";
uint8_t iconeTemp  = ICONE_CADENAS_FERME;
unsigned long tempsDebutMessageMs = 0;
unsigned long dureeMessageMs      = 1500;

LiquidCrystal_I2C lcd(ADDR_LCD, 16, 2);
BLEServer* pServeurBle           = nullptr;
BLECharacteristic* pCharAuthReq  = nullptr;
BLECharacteristic* pCharAuthResp = nullptr;

char dernierLcdL0[17]    = "";
char dernierLcdL1[17]    = "";
uint8_t derniereIconeLcd = ICONE_AUCUNE;

// --- Servomoteur SG90 et DELs d'etat ---
void initialiserServoSerrure() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
    ledcAttach(PIN_SERRURE, SERVO_FREQ_HZ, SERVO_RES_BITS);
#else
    ledcSetup(SERVO_LEDC_CH, SERVO_FREQ_HZ, SERVO_RES_BITS);
    ledcAttachPin(PIN_SERRURE, SERVO_LEDC_CH);
#endif
}

void appliquerSerrure(bool debarree) {
    std::lock_guard<std::mutex> verrou(mutexSerrure);
    uint32_t duty = debarree ? SERVO_DUTY_DEBARRE : SERVO_DUTY_BARRE;
#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
    ledcWrite(PIN_SERRURE, duty);
#else
    ledcWrite(SERVO_LEDC_CH, duty);
#endif
    digitalWrite(PIN_LED_VERTE, debarree ? HIGH : LOW);
    digitalWrite(PIN_LED_ROUGE, debarree ? LOW : HIGH);
}

const NoteBuzzer* obtenirSequenceSon(MotifSon motif) {
    switch (motif) {
        case SON_TOUCHE: return NOTES_TOUCHE;
        case SON_SUCCES: return NOTES_SUCCES;
        case SON_REFUS:  return NOTES_REFUS;
        case SON_ERREUR: return NOTES_ERREUR;
        case SON_VERROU: return NOTES_VERROU;
        default:         return nullptr;
    }
}

void demanderSonSousVerrou(MotifSon motif) {
    if (motif == SON_AUCUN) {
        return;
    }
    motifEnCours = motif;
    indexNoteBuzzer = 0;
    tempsDebutNoteMs = millis();
}

void effacerSaisiesSousVerrou() {
    memset(idSaisi, 0, sizeof(idSaisi));
    memset(nipSaisi, 0, sizeof(nipSaisi));
    idLongueur = 0;
    nipLongueur = 0;
}

void programmerMessageTempSousVerrou(const char* l0,
                                     const char* l1,
                                     uint8_t icone,
                                     unsigned long dureeMs,
                                     EtatCoffre prochainEtat) {
    snprintf(msgTempL0, sizeof(msgTempL0), "%s", l0);
    snprintf(msgTempL1, sizeof(msgTempL1), "%s", l1);
    iconeTemp = icone;
    dureeMessageMs = dureeMs;
    tempsDebutMessageMs = millis();
    etatApresMessage = prochainEtat;
    etatActuel = ETAT_MESSAGE_TEMP;
}

void formaterLigne16(char* dest, const char* texte, int largeur) {
    int len = static_cast<int>(strlen(texte));
    for (int i = 0; i < largeur; ++i) {
        dest[i] = (i < len) ? texte[i] : ' ';
    }
    dest[largeur] = '\0';
}

// --- BLE : connexion et deconnexion du Raspberry Pi ---
class CallbacksServeurBle : public BLEServerCallbacks {
    void onConnect(BLEServer* pServer) override {
        {
            std::lock_guard<std::mutex> verrou(mutexEtat);
            bleConnecte = true;
        }
        Serial.println("[BLE] Client connecte (Raspberry Pi).");
    }

    void onDisconnect(BLEServer* pServer) override {
        {
            std::lock_guard<std::mutex> verrou(mutexEtat);
            bleConnecte = false;
        }
        Serial.println("[BLE] Client deconnecte. Redemarrage de la publicite BLE...");
        pServer->startAdvertising();
    }
};

// --- BLE : reception de la reponse '1' ou '0' du Raspberry Pi ---
class CallbacksReponseAuth : public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic* pCharacteristic) override {

        auto valeur = pCharacteristic->getValue();
        if (valeur.length() == 0) {
            return;
        }

        char code = valeur[0];
        bool acceptee = false;
        bool valide = false;

        {
            std::lock_guard<std::mutex> verrou(mutexEtat);
            if (etatActuel == ETAT_ATTENTE_AUTH && !authTraitementEnCours) {
                if (code == '1') {
                    reponseAutorisee = true;
                    reponseRecue = true;
                    acceptee = true;
                    valide = true;
                } else if (code == '0') {
                    reponseAutorisee = false;
                    reponseRecue = true;
                    acceptee = false;
                    valide = true;
                }
            }
        }

        if (valide) {
            Serial.printf("[BLE] Reponse authentification recue: %s\n",
                          acceptee ? "AUTORISE (1)" : "REFUSE (0)");
        }
    }
};

// --- Ecran LCD I2C ---
void afficherLcdSiModifie(const char* texteL0, const char* texteL1, uint8_t icone) {
    char l0[17];
    char l1[17];

    int largeurL0 = (icone != ICONE_AUCUNE) ? 15 : 16;
    formaterLigne16(l0, texteL0, largeurL0);
    formaterLigne16(l1, texteL1, 16);

    std::lock_guard<std::mutex> verrou(mutexI2C);
    if (strcmp(l0, dernierLcdL0) == 0 &&
        strcmp(l1, dernierLcdL1) == 0 &&
        icone == derniereIconeLcd) {
        return;
    }

    lcd.setCursor(0, 0);
    lcd.print(l0);
    if (icone != ICONE_AUCUNE) {
        lcd.setCursor(15, 0);
        lcd.write(static_cast<uint8_t>(icone));
    }

    lcd.setCursor(0, 1);
    lcd.print(l1);

    snprintf(dernierLcdL0, sizeof(dernierLcdL0), "%s", l0);
    snprintf(dernierLcdL1, sizeof(dernierLcdL1), "%s", l1);
    derniereIconeLcd = icone;
}

// --- Clavier matriciel 4x4 ---
char scannerMatriceBrute() {
    char toucheDetectee = '\0';

    for (int col = 0; col < 4; ++col) {
        digitalWrite(PINS_COLONNES[col], HIGH);
        delayMicroseconds(50);

        for (int rang = 0; rang < 4; ++rang) {
            if (digitalRead(PINS_RANGEES[rang]) == HIGH) {
                toucheDetectee = CLAVIER_TOUCHES[rang][col];
                break;
            }
        }

        digitalWrite(PINS_COLONNES[col], LOW);
        delayMicroseconds(20);

        if (toucheDetectee != '\0') {
            break;
        }
    }

    return toucheDetectee;
}

char lireToucheClavier() {
    static char derniereToucheBrute = '\0';
    static char toucheStable        = '\0';
    static unsigned long dernierChangementMs = 0;

    char toucheBrute = scannerMatriceBrute();
    unsigned long maintenant = millis();

    if (toucheBrute != derniereToucheBrute) {
        derniereToucheBrute = toucheBrute;
        dernierChangementMs = maintenant;
    }

    if ((maintenant - dernierChangementMs) >= DELAI_ANTIREBOND_MS) {
        if (toucheBrute != toucheStable) {
            toucheStable = toucheBrute;
            if (toucheStable != '\0') {
                return toucheStable;
            }
        }
    }

    return '\0';
}

void mettreAJourAffichage() {
    EtatCoffre etatSnap;
    char idSnap[MAX_CHIFFRES + 1];
    uint8_t nipLenSnap = 0;
    bool porteSnap = false;
    bool alerteSnap = false;
    unsigned long debutDebarrureSnap = 0;
    unsigned long finAvertPorteSnap = 0;
    char tmpL0[17];
    char tmpL1[17];
    uint8_t tmpIcone = ICONE_CADENAS_FERME;

    {
        std::lock_guard<std::mutex> verrou(mutexEtat);
        etatSnap = etatActuel;
        snprintf(idSnap, sizeof(idSnap), "%s", idSaisi);
        nipLenSnap = nipLongueur;
        porteSnap = porteOuverte;
        alerteSnap = alertePorteOuverteActive;
        debutDebarrureSnap = tempsDebarrureMs;
        finAvertPorteSnap = tempsFinAvertissementPorte;
        snprintf(tmpL0, sizeof(tmpL0), "%s", msgTempL0);
        snprintf(tmpL1, sizeof(tmpL1), "%s", msgTempL1);
        tmpIcone = iconeTemp;
    }

    char ligne0[17] = "";
    char ligne1[17] = "";
    uint8_t icone = ICONE_CADENAS_FERME;
    unsigned long maintenant = millis();

    switch (etatSnap) {
        case ETAT_SAISIE_ID: {
            snprintf(ligne0, sizeof(ligne0), "ID (4-6 ch):");
            if (idSnap[0] == '\0') {
                snprintf(ligne1, sizeof(ligne1), "#=OK  *=Effacer");
            } else {
                snprintf(ligne1, sizeof(ligne1), "%-6s (#=OK)", idSnap);
            }
            icone = ICONE_CADENAS_FERME;
            break;
        }

        case ETAT_SAISIE_PIN: {
            snprintf(ligne0, sizeof(ligne0), "NIP (4-6 ch):");
            if (nipLenSnap == 0) {
                snprintf(ligne1, sizeof(ligne1), "#=OK  *=Retour");
            } else {
                char masque[MAX_CHIFFRES + 1];
                for (uint8_t i = 0; i < nipLenSnap && i < MAX_CHIFFRES; ++i) {
                    masque[i] = '*';
                }
                masque[nipLenSnap] = '\0';
                snprintf(ligne1, sizeof(ligne1), "%-6s (#=OK)", masque);
            }
            icone = ICONE_CADENAS_FERME;
            break;
        }

        case ETAT_ATTENTE_AUTH: {
            snprintf(ligne0, sizeof(ligne0), "Verification...");
            snprintf(ligne1, sizeof(ligne1), "Attente serveur");
            icone = ICONE_CADENAS_FERME;
            break;
        }

        case ETAT_DEBARRE: {
            icone = ICONE_CADENAS_OUVERT;
            if (alerteSnap) {
                snprintf(ligne0, sizeof(ligne0), "ALERTE: Ouvert!");
                snprintf(ligne1, sizeof(ligne1), "Fermez la porte!");
            } else if (maintenant < finAvertPorteSnap) {
                snprintf(ligne0, sizeof(ligne0), "Porte ouverte!");
                snprintf(ligne1, sizeof(ligne1), "Fermez la porte!");
            } else if (porteSnap) {
                snprintf(ligne0, sizeof(ligne0), "Coffre ouvert!");
                snprintf(ligne1, sizeof(ligne1), "Fermez la porte!");
            } else if ((maintenant - debutDebarrureSnap) < DUREE_ACCUEIL_OUVERT_MS) {
                snprintf(ligne0, sizeof(ligne0), "Acces autorise");
                snprintf(ligne1, sizeof(ligne1), "Coffre ouvert!");
            } else {
                snprintf(ligne0, sizeof(ligne0), "Coffre ouvert!");
                snprintf(ligne1, sizeof(ligne1), "D=Barrer");
            }
            break;
        }

        case ETAT_MESSAGE_TEMP: {
            snprintf(ligne0, sizeof(ligne0), "%s", tmpL0);
            snprintf(ligne1, sizeof(ligne1), "%s", tmpL1);
            icone = tmpIcone;
            break;
        }
    }

    afficherLcdSiModifie(ligne0, ligne1, icone);
}

// --- Tache FreeRTOS : Clavier, BLE et LCD ---
void tacheClavier(void* parametre) {
    (void)parametre;

    for (;;) {
        char touche = lireToucheClavier();

        bool envoyerNotificationBle      = false;
        bool doitDebarrer                = false;
        bool actionBarrerManuelle        = false;
        char chargeBle[20]               = "";
        char idPourLog[MAX_CHIFFRES + 1] = "";

        {
            std::lock_guard<std::mutex> verrou(mutexEtat);
            unsigned long maintenant = millis();

            if (etatActuel == ETAT_ATTENTE_AUTH && !authTraitementEnCours) {
                if (reponseRecue) {
                    bool autorise = reponseAutorisee;
                    reponseRecue = false;
                    effacerSaisiesSousVerrou();

                    if (autorise) {
                        authTraitementEnCours = true;
                        doitDebarrer = true;
                        demanderSonSousVerrou(SON_SUCCES);
                    } else {
                        demanderSonSousVerrou(SON_REFUS);
                        programmerMessageTempSousVerrou(
                            "Acces refuse", "ID/NIP invalide",
                            ICONE_CADENAS_FERME, 2000, ETAT_SAISIE_ID);
                    }
                } else if (!bleConnecte) {
                    effacerSaisiesSousVerrou();
                    demanderSonSousVerrou(SON_ERREUR);
                    programmerMessageTempSousVerrou(
                        "Serveur BLE", "hors ligne!",
                        ICONE_CADENAS_FERME, 2500, ETAT_SAISIE_ID);
                } else if ((maintenant - tempsDebutAuthMs) >= DELAI_TIMEOUT_BLE_MS) {
                    effacerSaisiesSousVerrou();
                    demanderSonSousVerrou(SON_ERREUR);
                    programmerMessageTempSousVerrou(
                        "Delai depasse", "Serveur absent",
                        ICONE_CADENAS_FERME, 2500, ETAT_SAISIE_ID);
                }
            }

            if (etatActuel == ETAT_MESSAGE_TEMP &&
                (maintenant - tempsDebutMessageMs) >= dureeMessageMs) {
                etatActuel = etatApresMessage;
            }

            if (touche != '\0') {
                demanderSonSousVerrou(SON_TOUCHE);

                if (etatActuel == ETAT_SAISIE_ID) {
                    if (touche >= '0' && touche <= '9') {
                        if (idLongueur < MAX_CHIFFRES) {
                            idSaisi[idLongueur++] = touche;
                            idSaisi[idLongueur] = '\0';
                        }
                    } else if (touche == '*') {
                        if (idLongueur > 0) {
                            idSaisi[--idLongueur] = '\0';
                        }
                    } else if (touche == '#') {
                        if (idLongueur >= MIN_CHIFFRES && idLongueur <= MAX_CHIFFRES) {
                            memset(nipSaisi, 0, sizeof(nipSaisi));
                            nipLongueur = 0;
                            etatActuel = ETAT_SAISIE_PIN;
                        } else {
                            demanderSonSousVerrou(SON_ERREUR);
                            programmerMessageTempSousVerrou(
                                "4 a 6 chiffres!", "Reessayez...",
                                ICONE_CADENAS_FERME, 1500, ETAT_SAISIE_ID);
                        }
                    }
                } else if (etatActuel == ETAT_SAISIE_PIN) {
                    if (touche >= '0' && touche <= '9') {
                        if (nipLongueur < MAX_CHIFFRES) {
                            nipSaisi[nipLongueur++] = touche;
                            nipSaisi[nipLongueur] = '\0';
                        }
                    } else if (touche == '*') {
                        if (nipLongueur > 0) {
                            nipSaisi[--nipLongueur] = '\0';
                        } else {
                            effacerSaisiesSousVerrou();
                            etatActuel = ETAT_SAISIE_ID;
                        }
                    } else if (touche == '#') {
                        if (nipLongueur >= MIN_CHIFFRES && nipLongueur <= MAX_CHIFFRES) {
                            if (!bleConnecte) {
                                effacerSaisiesSousVerrou();
                                demanderSonSousVerrou(SON_ERREUR);
                                programmerMessageTempSousVerrou(
                                    "Serveur BLE", "hors ligne!",
                                    ICONE_CADENAS_FERME, 2500, ETAT_SAISIE_ID);
                            } else {
                                snprintf(chargeBle, sizeof(chargeBle), "%s:%s", idSaisi, nipSaisi);
                                snprintf(idPourLog, sizeof(idPourLog), "%s", idSaisi);
                                envoyerNotificationBle = true;
                                reponseRecue = false;
                                reponseAutorisee = false;
                                tempsDebutAuthMs = maintenant;
                                etatActuel = ETAT_ATTENTE_AUTH;
                            }
                        } else {
                            demanderSonSousVerrou(SON_ERREUR);
                            programmerMessageTempSousVerrou(
                                "4 a 6 chiffres!", "Reessayez...",
                                ICONE_CADENAS_FERME, 1500, ETAT_SAISIE_PIN);
                        }
                    }
                } else if (etatActuel == ETAT_DEBARRE) {
                    if (touche == 'D') {
                        if (!porteOuverte) {
                            actionBarrerManuelle = true;
                            alertePorteOuverteActive = false;
                            porteAEteOuverte = false;
                            fermetureDetectee = false;
                            effacerSaisiesSousVerrou();
                            demanderSonSousVerrou(SON_VERROU);
                            programmerMessageTempSousVerrou(
                                "Verrouillage...", "Coffre barre",
                                ICONE_CADENAS_FERME, 1500, ETAT_SAISIE_ID);
                        } else {
                            demanderSonSousVerrou(SON_ERREUR);
                            tempsFinAvertissementPorte = maintenant + 1500;
                        }
                    }
                }
            }
        }

        // --- BLE : envoi de la demande "<id>:<nip>" au Raspberry Pi ---
        if (envoyerNotificationBle) {
            Serial.printf("[AUTH] Envoi requete BLE pour ID=%s\n", idPourLog);
            pCharAuthReq->setValue(reinterpret_cast<uint8_t*>(chargeBle), strlen(chargeBle));
            pCharAuthReq->notify();
            memset(chargeBle, 0, sizeof(chargeBle));
        }

        if (doitDebarrer) {
            appliquerSerrure(true);
            Serial.println("[SERRURE] Acces autorise -> DEBARREE (SG90=90 deg, DEL Verte ON)");

            std::lock_guard<std::mutex> verrou(mutexEtat);
            authTraitementEnCours = false;
            etatActuel = ETAT_DEBARRE;
            tempsDebarrureMs = millis();
            fermetureDetectee = false;
            porteAEteOuverte = porteOuverte;
            if (porteOuverte) {
                tempsOuverturePorteMs = tempsDebarrureMs;
            }
        }

        if (actionBarrerManuelle) {
            appliquerSerrure(false);
            Serial.println("[SERRURE] Verrouillage manuel (D) -> BARREE (SG90=0 deg, DEL Rouge ON)");
        }

        mettreAJourAffichage();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

// --- Tache FreeRTOS : Capteur de porte, Securite et Buzzer ---
void tacheCapteurEtSecurite(void* parametre) {
    (void)parametre;

    bool dernierEtatCandidat  = false;
    uint8_t compteurStabilite = 0;
    uint8_t diviseurPorte     = 0;
    uint16_t derniereFreqHz   = 0;

    for (;;) {
        bool echantillonnerPorte = (diviseurPorte == 0);
        diviseurPorte = (diviseurPorte + 1) % 2;

        bool lectureActuelle = echantillonnerPorte
                                   ? (digitalRead(PIN_CAPTEUR_PORTE) == HIGH)
                                   : false;

        bool actionBarrerAuto  = false;
        const char* raisonLock = "";
        uint16_t freqCibleHz   = 0;

        {
            std::lock_guard<std::mutex> verrou(mutexEtat);
            unsigned long maintenant = millis();

            if (echantillonnerPorte) {
                if (lectureActuelle != porteOuverte) {
                    if (lectureActuelle == dernierEtatCandidat) {
                        if (++compteurStabilite >= CONFIRMATIONS_PORTE) {
                            porteOuverte = lectureActuelle;
                            compteurStabilite = 0;

                            if (porteOuverte) {
                                tempsOuverturePorteMs = maintenant;
                                fermetureDetectee = false;
                                if (etatActuel == ETAT_DEBARRE) {
                                    porteAEteOuverte = true;
                                }
                                Serial.println("[PORTE] Ouverture detectee (GPIO23=HIGH)");
                            } else {
                                alertePorteOuverteActive = false;
                                if (etatActuel == ETAT_DEBARRE && porteAEteOuverte) {
                                    fermetureDetectee = true;
                                    tempsFermeturePorteMs = maintenant;
                                }
                                Serial.println("[PORTE] Fermeture detectee (GPIO23=LOW)");
                            }
                        }
                    } else {
                        dernierEtatCandidat = lectureActuelle;
                        compteurStabilite = 1;
                    }
                } else {
                    compteurStabilite = 0;
                }
            }

            if (etatActuel == ETAT_DEBARRE) {

                if (porteOuverte &&
                    (maintenant - tempsOuverturePorteMs) >= DELAI_ALERTE_PORTE_OUVERTE_MS) {
                    if (!alertePorteOuverteActive) {
                        Serial.println("[ALERTE] Porte ouverte depuis plus de 20 s !");
                    }
                    alertePorteOuverteActive = true;
                }

                if (!porteOuverte && porteAEteOuverte && fermetureDetectee &&
                    (maintenant - tempsFermeturePorteMs) >= DELAI_VERROU_APRES_FERMETURE_MS) {
                    actionBarrerAuto = true;
                    raisonLock = "Fermeture apres ouverture";
                }

                else if (!porteOuverte && !porteAEteOuverte &&
                         (maintenant - tempsDebarrureMs) >= DELAI_VERROU_INACTIVITE_MS) {
                    actionBarrerAuto = true;
                    raisonLock = "Inactivite (15 s porte fermee)";
                }

                if (actionBarrerAuto) {
                    alertePorteOuverteActive = false;
                    porteAEteOuverte = false;
                    fermetureDetectee = false;
                    effacerSaisiesSousVerrou();
                    demanderSonSousVerrou(SON_VERROU);
                    programmerMessageTempSousVerrou(
                        "Verrouillage...", "Coffre barre",
                        ICONE_CADENAS_FERME, 1500, ETAT_SAISIE_ID);
                }
            } else {
                alertePorteOuverteActive = false;
            }

            if (alertePorteOuverteActive) {
                freqCibleHz = (((maintenant / PERIODE_BIP_ALERTE_MS) % 2) == 0) ? 2600 : 0;
            } else if (motifEnCours != SON_AUCUN) {
                const NoteBuzzer* seq = obtenirSequenceSon(motifEnCours);
                if (seq != nullptr) {
                    while (seq[indexNoteBuzzer].dureeMs > 0 &&
                           (maintenant - tempsDebutNoteMs) >= seq[indexNoteBuzzer].dureeMs) {
                        tempsDebutNoteMs += seq[indexNoteBuzzer].dureeMs;
                        ++indexNoteBuzzer;
                    }
                    if (seq[indexNoteBuzzer].dureeMs == 0) {
                        motifEnCours = SON_AUCUN;
                        freqCibleHz = 0;
                    } else {
                        freqCibleHz = seq[indexNoteBuzzer].freqHz;
                    }
                } else {
                    motifEnCours = SON_AUCUN;
                    freqCibleHz = 0;
                }
            } else {
                freqCibleHz = 0;
            }
        }

        if (freqCibleHz != derniereFreqHz) {
            if (freqCibleHz > 0) {
                tone(PIN_ALERTE, freqCibleHz);
            } else {
                noTone(PIN_ALERTE);
                digitalWrite(PIN_ALERTE, LOW);
            }
            derniereFreqHz = freqCibleHz;
        }

        if (actionBarrerAuto) {
            appliquerSerrure(false);
            Serial.printf("[AUTO-LOCK] %s -> BARREE (SG90=0 deg, DEL Rouge ON)\n", raisonLock);
        }

        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

// --- Initialisation BLE et ESP32 ---
void initialiserBle() {
    BLEDevice::init(DEVICE_NAME);

    pServeurBle = BLEDevice::createServer();
    pServeurBle->setCallbacks(new CallbacksServeurBle());

    BLEService* pService = pServeurBle->createService(SERVICE_UUID);

    pCharAuthReq = pService->createCharacteristic(
        AUTH_REQ_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY
    );
    pCharAuthReq->addDescriptor(new BLE2902());
    uint8_t initReq = '\0';
    pCharAuthReq->setValue(&initReq, 0);

    pCharAuthResp = pService->createCharacteristic(
        AUTH_RESP_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE
    );
    pCharAuthResp->setCallbacks(new CallbacksReponseAuth());
    uint8_t initResp = '0';
    pCharAuthResp->setValue(&initResp, 1);

    pService->start();

    BLEAdvertising* pAdvertising = BLEDevice::getAdvertising();
    pAdvertising->addServiceUUID(SERVICE_UUID);
    pAdvertising->setScanResponse(true);
    pAdvertising->setMinPreferred(0x06);
    pAdvertising->setMinPreferred(0x12);
    BLEDevice::startAdvertising();

    Serial.printf("[BLE] Serveur '%s' actif et en diffusion.\n", DEVICE_NAME);
}

void setup() {

    pinMode(PIN_LED_VERTE, OUTPUT);
    pinMode(PIN_LED_ROUGE, OUTPUT);
    initialiserServoSerrure();
    appliquerSerrure(false);

    pinMode(PIN_ALERTE, OUTPUT);
    digitalWrite(PIN_ALERTE, LOW);
    pinMode(PIN_CAPTEUR_PORTE, INPUT_PULLUP);

    Serial.begin(115200);
    Serial.println("\n=== Demarrage Controleur Coffre-Fort ESP32 ===");
    Serial.println("[SERRURE] Etat initial: BARREE (SG90=0 deg sur GPIO16, DEL Rouge ON)");

    for (int col = 0; col < 4; ++col) {
        pinMode(PINS_COLONNES[col], OUTPUT);
        digitalWrite(PINS_COLONNES[col], LOW);
    }
    for (int rang = 0; rang < 4; ++rang) {
        pinMode(PINS_RANGEES[rang], INPUT_PULLDOWN);
    }

    // --- I2C : initialisation du bus (SDA=21, SCL=22) et de l'ecran LCD 0x3F ---
    Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
    Wire.setClock(I2C_CLOCK_HZ);
    lcd.init();
    lcd.backlight();
    lcd.createChar(ICONE_CADENAS_FERME, iconeCadenasFerme);
    lcd.createChar(ICONE_CADENAS_OUVERT, iconeCadenasOuvert);
    Wire.setClock(I2C_CLOCK_HZ);

    afficherLcdSiModifie("Initialisation", "Coffre-fort...", ICONE_CADENAS_FERME);

    porteOuverte = (digitalRead(PIN_CAPTEUR_PORTE) == HIGH);
    Serial.printf("[PORTE] Etat initial: %s (GPIO23=%s)\n",
                  porteOuverte ? "OUVERTE" : "FERMEE",
                  porteOuverte ? "HIGH" : "LOW");

    initialiserBle();

    xTaskCreate(tacheClavier, "tacheClavier", 8192, nullptr, 2, nullptr);
    xTaskCreate(tacheCapteurEtSecurite, "tacheCapteurEtSecurite", 6144, nullptr, 1, nullptr);

    Serial.println("[FREERTOS] Taches demarrees. Systeme pret.");
}

void loop() {
    vTaskDelay(pdMS_TO_TICKS(1000));
}
