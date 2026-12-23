# Coffre-Fort Connecté IoT — ESP32 & Raspberry Pi

Système de contrôle d'accès pour coffre-fort intelligent combinant un contrôleur matériel **ESP32** (clavier matriciel 4×4, serrure à servomoteur, capteur de porte, écran LCD, buzzer) et un serveur d'authentification **Python / Flask** sur **Raspberry Pi** avec communication **BLE** et **I2C**, gestion des utilisateurs et journalisation des accès.

## Fonctionnalités

- **Authentification par NIP (4 à 6 chiffres)** saisi sur le clavier matriciel 4×4 de l'ESP32 et validé par le Raspberry Pi
- **Double protocole de communication** : Bluetooth Low Energy (`bleak`) et I2C (`smbus2`)
- **Sécurité physique automatisée** : commande de serrure par servomoteur SG90, capteur d'état de porte avec anti-rebond, reverrouillage automatique après fermeture ou inactivité, alertes sonores (buzzer) et visuelles (DELs + LCD I2C)
- **Interface web d'administration (Flask)** : ajout, modification et activation/désactivation des utilisateurs, consultation des journaux d'accès, persistance JSON sécurisée par verrou (`threading.Lock`)

## Composantes matérielles (ESP32)

- **Clavier matriciel 4×4** : rangées (`32, 33, 25, 26`) et colonnes (`27, 14, 12, 13`)
- **Serrure** : servomoteur SG90 (`PIN 16`, PWM 50 Hz)
- **Écran LCD I2C** : `SDA=21`, `SCL=22`, adresse `0x3F`
- **Capteurs & signaux** : capteur de porte (`PIN 23`), buzzer passif (`PIN 15`), DEL verte (`18`), DEL rouge (`19`)
- **Serveur BLE** : `CoffreFort_ESP32`

## Structure du dépôt

```text
├── esp32_controleur_coffre/
│   └── esp32_controleur_coffre.ino  # Firmware ESP32 (clavier, servo, LCD, BLE)
└── raspberry_pi/
    ├── app.py                       # Serveur Flask (API, UI admin, gestion JSON thread-safe)
    ├── ble_auth_service.py          # Client d'authentification BLE (bleak)
    ├── i2c_auth_service.py          # Service d'authentification I2C (smbus2)
    ├── db.json                      # Base de données locale (utilisateurs & journaux)
    ├── requirements.txt             # Dépendances Python (Flask, bleak, smbus2)
    ├── static/style.css
    └── templates/                   # Interface web d'administration
```

## Installation & Exécution (Raspberry Pi)

```bash
cd raspberry_pi
python3 -m venv venv
source venv/bin/activate
pip install -r requirements.txt

# Lancer le serveur web d'administration (port 5000)
python3 app.py --host 0.0.0.0 --port 5000

# Lancer avec le client BLE activé vers CoffreFort_ESP32
python3 app.py --host 0.0.0.0 --port 5000 --with-ble
```

## Technologies utilisées

- **Embarqué** : C++, Arduino / ESP32, BLE (GATT), I2C, PWM (SG90)
- **Backend** : Python 3, Flask, `bleak`, `smbus2`
- **Frontend** : HTML5, Jinja2, CSS3
