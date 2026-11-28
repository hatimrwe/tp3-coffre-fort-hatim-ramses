from __future__ import annotations

import logging
import threading
import time
from typing import Any

try:
    from smbus2 import SMBus
except ImportError:
    SMBus = None

from app import verifier_authentification
from ble_auth_service import parser_requete_auth

I2C_BUS_ID = 1
ESP32_AUTH_I2C_ADDR = 0x12
REG_DEMANDE_AUTH = 0x10
REG_REPONSE_AUTH = 0x11
TAILLE_BLOC_I2C = 32

logger = logging.getLogger(__name__)


def traiter_requete_i2c(
    bus: Any,
    addr: int = ESP32_AUTH_I2C_ADDR,
    db_path: str | None = None,
) -> bool | None:

    bloc = bus.read_i2c_block_data(addr, REG_DEMANDE_AUTH, TAILLE_BLOC_I2C)
    if not bloc or bloc[0] != 0x01:
        return None

    brut = bytes(bloc[1:]).split(b"\x00", 1)[0]
    identifiants = parser_requete_auth(brut)

    if identifiants is None:
        logger.warning("Trame I2C malformée reçue : %r", brut)
        bus.write_byte_data(addr, REG_REPONSE_AUTH, 0x00)
        return False

    user_id, pin = identifiants
    autorise, raison = verifier_authentification(user_id, pin, db_path=db_path)
    bus.write_byte_data(addr, REG_REPONSE_AUTH, 0x01 if autorise else 0x00)

    logger.info(
        "Requête I2C traitée | id=%s | autorisé=%s | raison=%s",
        user_id,
        autorise,
        raison,
    )
    return autorise


def boucle_i2c(
    bus_id: int = I2C_BUS_ID,
    addr: int = ESP32_AUTH_I2C_ADDR,
    intervalle: float = 0.2,
    db_path: str | None = None,
    stop_event: threading.Event | None = None,
) -> None:

    if SMBus is None:
        raise RuntimeError(
            "La bibliothèque 'smbus2' est requise sur Raspberry Pi pour le mode I2C."
        )

    logger.info(
        "Démarrage du service d'authentification I2C de secours (bus=%d, addr=0x%02X)...",
        bus_id,
        addr,
    )

    with SMBus(bus_id) as bus:
        while stop_event is None or not stop_event.is_set():
            try:
                traiter_requete_i2c(bus, addr=addr, db_path=db_path)
            except OSError as exc:
                logger.warning("Erreur de lecture/écriture I2C : %s", exc)
            except Exception as exc:
                logger.exception("Erreur inattendue dans la boucle I2C : %s", exc)

            if stop_event is not None:
                if stop_event.wait(intervalle):
                    break
            else:
                time.sleep(intervalle)


if __name__ == "__main__":
    logging.basicConfig(
        level=logging.INFO,
        format="%(asctime)s [%(levelname)s] %(name)s: %(message)s",
    )
    try:
        boucle_i2c()
    except KeyboardInterrupt:
        logger.info("Arrêt du service I2C demandé par l'utilisateur.")
