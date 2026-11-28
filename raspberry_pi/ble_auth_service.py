from __future__ import annotations

import asyncio
import logging
from typing import Any

try:
    from bleak import BleakClient, BleakScanner
    from bleak.exc import BleakError
except ImportError:
    BleakClient = None
    BleakScanner = None

    class BleakError(Exception):
        """Exception de repli lorsque bleak n'est pas installé."""


from app import verifier_authentification

# --- BLE : constantes GATT partagees avec l'ESP32 ---
DEVICE_NAME = "CoffreFort_ESP32"
SERVICE_UUID = "df0a1236-f7ce-4f49-8ca1-3677b84b58c0"
AUTH_REQ_UUID = "563a715c-d3c5-4817-9e6d-ee6aec89e223"
AUTH_RESP_UUID = "563a715c-d3c5-4817-9e6d-ee6aec89e222"

logger = logging.getLogger(__name__)


# --- BLE : decodage de la trame "<user_id>:<pin>" ---
def parser_requete_auth(payload: bytes | bytearray | str) -> tuple[str, str] | None:

    if isinstance(payload, (bytes, bytearray)):
        texte = payload.decode("utf-8", errors="replace")
    elif isinstance(payload, str):
        texte = payload
    else:
        return None

    texte = texte.replace("\x00", "").strip()
    if ":" not in texte:
        return None

    user_id, pin = texte.split(":", 1)
    return user_id.strip(), pin.strip()


# --- BLE : validation de la demande et reponse '1' ou '0' sur AUTH_RESP_UUID ---
async def traiter_requete_ble(
    client: Any,
    data: bytes | bytearray,
    db_path: str | None = None,
) -> bool:
    identifiants = parser_requete_auth(data)
    if identifiants is None:
        logger.warning("Trame BLE malformée reçue : %r", bytes(data))
        await client.write_gatt_char(AUTH_RESP_UUID, b"0", response=True)
        return False

    user_id, pin = identifiants
    autorise, raison = await asyncio.to_thread(
        verifier_authentification, user_id, pin, db_path
    )
    reponse = b"1" if autorise else b"0"

    await client.write_gatt_char(AUTH_RESP_UUID, reponse, response=True)
    logger.info(
        "Requête BLE traitée | id=%s | autorisé=%s | raison=%s",
        user_id,
        autorise,
        raison,
    )
    return autorise


async def _attendre_arret(
    delai: float, stop_event: asyncio.Event | None = None
) -> bool:
    """Attend ``delai`` secondes ou retourne True immédiatement si ``stop_event`` est actif."""
    if stop_event is None:
        await asyncio.sleep(delai)
        return False
    try:
        await asyncio.wait_for(stop_event.wait(), timeout=delai)
        return True
    except asyncio.TimeoutError:
        return False


async def _trouver_appareil_esp32(scan_timeout: float = 5.0) -> Any:

    if BleakScanner is None:
        raise RuntimeError(
            "La bibliothèque 'bleak' est requise pour démarrer le service BLE."
        )

    def _correspond(device: Any, adv_data: Any) -> bool:
        if getattr(device, "name", None) == DEVICE_NAME:
            return True
        uuids = getattr(adv_data, "service_uuids", None) or []
        return SERVICE_UUID.lower() in [u.lower() for u in uuids]

    return await BleakScanner.find_device_by_filter(
        _correspond, timeout=scan_timeout
    )


# --- BLE : scan, connexion a l'ESP32, abonnement aux notifications et reconnexion auto ---
async def boucle_client_ble(
    db_path: str | None = None,
    scan_timeout: float = 5.0,
    reconnect_delay: float = 3.0,
    stop_event: asyncio.Event | None = None,
) -> None:
    if BleakScanner is None or BleakClient is None:
        raise RuntimeError(
            "La bibliothèque 'bleak' est requise pour exécuter le client BLE."
        )

    logger.info(
        "Démarrage du service d'authentification BLE (cible : %s)...",
        DEVICE_NAME,
    )

    while stop_event is None or not stop_event.is_set():
        try:
            appareil = await _trouver_appareil_esp32(scan_timeout=scan_timeout)
            if appareil is None:
                logger.debug(
                    "Appareil %s introuvable, nouvelle recherche dans %.1fs...",
                    DEVICE_NAME,
                    reconnect_delay,
                )
                if await _attendre_arret(reconnect_delay, stop_event):
                    break
                continue

            loop = asyncio.get_running_loop()
            file_requetes: asyncio.Queue[bytes] = asyncio.Queue()
            deconnecte_event = asyncio.Event()

            def _on_disconnect(_client: Any) -> None:
                logger.warning("Déconnexion BLE détectée (%s).", DEVICE_NAME)
                loop.call_soon_threadsafe(deconnecte_event.set)

            def _on_notify(_sender: Any, data: bytearray) -> None:
                loop.call_soon_threadsafe(file_requetes.put_nowait, bytes(data))

            logger.info(
                "Connexion à %s (%s)...",
                getattr(appareil, "name", DEVICE_NAME),
                getattr(appareil, "address", "adresse inconnue"),
            )

            async with BleakClient(
                appareil, disconnected_callback=_on_disconnect
            ) as client:
                logger.info("Connecté à %s. Abonnement à %s.", DEVICE_NAME, AUTH_REQ_UUID)
                await client.start_notify(AUTH_REQ_UUID, _on_notify)

                while (
                    client.is_connected
                    and not deconnecte_event.is_set()
                    and (stop_event is None or not stop_event.is_set())
                ):
                    tache_msg = asyncio.create_task(file_requetes.get())
                    tache_deco = asyncio.create_task(deconnecte_event.wait())
                    taches = [tache_msg, tache_deco]
                    tache_stop = None
                    if stop_event is not None:
                        tache_stop = asyncio.create_task(stop_event.wait())
                        taches.append(tache_stop)

                    terminees, en_cours = await asyncio.wait(
                        taches, return_when=asyncio.FIRST_COMPLETED
                    )
                    for tache in en_cours:
                        tache.cancel()

                    if tache_msg in terminees:
                        trame = tache_msg.result()
                        try:
                            await traiter_requete_ble(
                                client, trame, db_path=db_path
                            )
                        except BleakError as exc:
                            logger.error(
                                "Erreur GATT lors de la réponse BLE : %s", exc
                            )
                            break

                if client.is_connected:
                    try:
                        await client.stop_notify(AUTH_REQ_UUID)
                    except BleakError:
                        pass

        except BleakError as exc:
            logger.error("Erreur BLE : %s. Reconnexion dans %.1fs...", exc, reconnect_delay)
        except OSError as exc:
            logger.error(
                "Adaptateur Bluetooth indisponible ou erreur OS (%s). Nouvelle tentative dans %.1fs...",
                exc,
                reconnect_delay,
            )
        except asyncio.CancelledError:
            logger.info("Service BLE interrompu.")
            raise
        except Exception as exc:
            logger.exception("Erreur inattendue dans la boucle BLE : %s", exc)

        if await _attendre_arret(reconnect_delay, stop_event):
            break


def demarrer_service_ble_sync(
    db_path: str | None = None,
    scan_timeout: float = 5.0,
    reconnect_delay: float = 3.0,
) -> None:
    """Enveloppe synchrone permettant d'exécuter le service BLE dans un thread."""
    asyncio.run(
        boucle_client_ble(
            db_path=db_path,
            scan_timeout=scan_timeout,
            reconnect_delay=reconnect_delay,
        )
    )


if __name__ == "__main__":
    logging.basicConfig(
        level=logging.INFO,
        format="%(asctime)s [%(levelname)s] %(name)s: %(message)s",
    )
    try:
        demarrer_service_ble_sync()
    except KeyboardInterrupt:
        logger.info("Arrêt demandé par l'utilisateur.")
