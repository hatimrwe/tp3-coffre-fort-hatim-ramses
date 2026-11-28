from __future__ import annotations

import argparse
from datetime import datetime
import hmac
import json
import logging
import os
import re
import tempfile
import threading
from typing import Any

from flask import (
    Flask,
    current_app,
    flash,
    jsonify,
    redirect,
    render_template,
    request,
    url_for,
)

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
DEFAULT_DB_PATH = os.path.join(BASE_DIR, "db.json")
DB_PATH = os.environ.get("COFFRE_DB_PATH", DEFAULT_DB_PATH)


# --- Base de donnees JSON (verrou thread-safe) ---
db_lock = threading.Lock()


CODE_REGEX = re.compile(r"^[0-9]{4,6}$")

logger = logging.getLogger(__name__)


def est_code_valide(valeur: Any) -> bool:
    """Vérifie qu'un identifiant ou NIP contient exactement 4 à 6 chiffres."""
    if not isinstance(valeur, str):
        return False
    return bool(CODE_REGEX.fullmatch(valeur))


def _resoudre_chemin_db(db_path: str | os.PathLike[str] | None = None) -> str:
    """Résout le chemin vers le fichier JSON actif."""
    if db_path is not None:
        return os.fspath(db_path)
    try:
        app_db_path = current_app.config.get("DB_PATH")
        if app_db_path:
            return os.fspath(app_db_path)
    except RuntimeError:

        pass
    return DB_PATH


def _normaliser_db(donnees: Any) -> dict[str, list[dict[str, Any]]]:

    if not isinstance(donnees, dict):
        return {"utilisateurs": [], "journaux": []}
    utilisateurs = donnees.get("utilisateurs")
    journaux = donnees.get("journaux")
    return {
        "utilisateurs": list(utilisateurs) if isinstance(utilisateurs, list) else [],
        "journaux": list(journaux) if isinstance(journaux, list) else [],
    }


def _charger_db_sans_verrou(chemin: str) -> dict[str, list[dict[str, Any]]]:
    """Charge la base JSON sans acquérir db_lock (appelant déjà verrouillé)."""
    if not os.path.exists(chemin):
        return {"utilisateurs": [], "journaux": []}
    with open(chemin, "r", encoding="utf-8") as fichier:
        contenu = fichier.read().strip()
        if not contenu:
            return {"utilisateurs": [], "journaux": []}
        return _normaliser_db(json.loads(contenu))


def _sauvegarder_db_sans_verrou(
    donnees: dict[str, Any], chemin: str
) -> None:
    """Sauvegarde atomique de la base JSON sans acquérir db_lock."""
    dossier = os.path.dirname(os.path.abspath(chemin))
    os.makedirs(dossier, exist_ok=True)
    donnees_propres = _normaliser_db(donnees)

    fd, chemin_tmp = tempfile.mkstemp(
        prefix=".db_tmp_", suffix=".json", dir=dossier
    )
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as fichier_tmp:
            json.dump(donnees_propres, fichier_tmp, indent=2, ensure_ascii=False)
            fichier_tmp.write("\n")
        os.replace(chemin_tmp, chemin)
    except Exception:
        if os.path.exists(chemin_tmp):
            os.remove(chemin_tmp)
        raise


def charger_db(
    db_path: str | os.PathLike[str] | None = None,
) -> dict[str, list[dict[str, Any]]]:

    chemin = _resoudre_chemin_db(db_path)
    with db_lock:
        return _charger_db_sans_verrou(chemin)


def sauvegarder_db(
    donnees: dict[str, Any],
    db_path: str | os.PathLike[str] | None = None,
) -> None:

    chemin = _resoudre_chemin_db(db_path)
    with db_lock:
        _sauvegarder_db_sans_verrou(donnees, chemin)


# --- Authentification et journalisation dans db.json ---
def verifier_authentification(
    user_id: Any,
    pin: Any,
    db_path: str | os.PathLike[str] | None = None,
) -> tuple[bool, str]:

    chemin = _resoudre_chemin_db(db_path)
    id_str = "" if user_id is None else str(user_id).strip()
    pin_str = "" if pin is None else str(pin).strip()
    horodatage = datetime.now().strftime("%Y-%m-%d %H:%M:%S")

    with db_lock:
        db = _charger_db_sans_verrou(chemin)

        autorise = False
        nom_journal = "Inconnu"
        raison = ""
        message = ""

        if not est_code_valide(id_str) or not est_code_valide(pin_str):
            raison = "Format ID ou NIP invalide (4 à 6 chiffres requis)"
            message = raison
        else:
            utilisateur = next(
                (u for u in db["utilisateurs"] if str(u.get("id", "")) == id_str),
                None,
            )
            if utilisateur is None:
                raison = "Utilisateur inconnu"
                message = raison
            else:
                nom_journal = str(utilisateur.get("nom", "")).strip() or "Inconnu"
                if not bool(utilisateur.get("actif", False)):
                    raison = "Compte désactivé"
                    message = raison
                elif not hmac.compare_digest(str(utilisateur.get("pin", "")), pin_str):
                    raison = "NIP incorrect"
                    message = raison
                else:
                    autorise = True
                    raison = "Authentification réussie"
                    message = f"Accès autorisé pour {nom_journal}"

        db["journaux"].append(
            {
                "timestamp": horodatage,
                "user_id": id_str if id_str else "(vide)",
                "nom": nom_journal,
                "autorise": autorise,
                "raison": raison,
            }
        )
        _sauvegarder_db_sans_verrou(db, chemin)

    return autorise, message


def _parser_actif_creation(form: Any) -> bool:
    """Interprète la case à cocher 'actif' lors de la création d'utilisateur."""
    if "actif_present" in form:
        return "actif" in form
    if "actif" not in form:
        return True
    valeur = str(form.get("actif", "")).strip().lower()
    return valeur not in {"0", "false", "off", "non", ""}


def _parser_actif_modification(form: Any) -> bool:
    """Interprète la case à cocher 'actif' lors de la modification d'utilisateur."""
    if "actif" not in form:
        return False
    valeur = str(form.get("actif", "")).strip().lower()
    return valeur not in {"0", "false", "off", "non", ""}


# --- Serveur Web HTTP Flask (tableau de bord, utilisateurs et API) ---
def create_app(db_path: str | os.PathLike[str] | None = None) -> Flask:
    """Fabrique l'application Flask configurée avec un fichier JSON spécifique."""
    flask_app = Flask(__name__)
    flask_app.secret_key = os.environ.get(
        "FLASK_SECRET_KEY", "tp3-coffre-fort-cle-secrete"
    )
    flask_app.config["DB_PATH"] = os.fspath(db_path) if db_path is not None else None

    @flask_app.route("/", methods=["GET"])
    def index() -> str:
        """Affiche le tableau de bord des journaux de connexion (plus récents en premier)."""
        db = charger_db()
        journaux = db["journaux"]
        journaux_recents = list(reversed(journaux))

        total = len(journaux)
        autorises = sum(1 for j in journaux if j.get("autorise") is True)
        refuses = total - autorises

        stats = {
            "total": total,
            "autorises": autorises,
            "refuses": refuses,
            "utilisateurs_actifs": sum(
                1 for u in db["utilisateurs"] if u.get("actif") is True
            ),
            "utilisateurs_total": len(db["utilisateurs"]),
        }
        return render_template("index.html", journaux=journaux_recents, stats=stats)

    @flask_app.route("/utilisateurs", methods=["GET", "POST"])
    def liste_utilisateurs() -> Any:
        """Liste les utilisateurs ou crée un nouvel utilisateur après validation."""
        chemin = _resoudre_chemin_db()

        if request.method == "POST":
            user_id = request.form.get("id", "").strip()
            nom = request.form.get("nom", "").strip()
            pin = request.form.get("pin", "").strip()
            actif = _parser_actif_creation(request.form)

            erreur = None
            if not nom:
                erreur = "Le nom de l'utilisateur est obligatoire."
            elif not est_code_valide(user_id):
                erreur = "L'identifiant doit contenir entre 4 et 6 chiffres."
            elif not est_code_valide(pin):
                erreur = "Le NIP doit contenir entre 4 et 6 chiffres."

            with db_lock:
                db = _charger_db_sans_verrou(chemin)
                if erreur is None and any(
                    str(u.get("id", "")) == user_id for u in db["utilisateurs"]
                ):
                    erreur = f"L'identifiant {user_id} existe déjà."

                if erreur is not None:
                    flash(erreur, "error")
                    return (
                        render_template(
                            "utilisateurs.html",
                            utilisateurs=db["utilisateurs"],
                            form_data={
                                "id": user_id,
                                "nom": nom,
                                "actif": actif,
                            },
                        ),
                        400,
                    )

                db["utilisateurs"].append(
                    {
                        "id": user_id,
                        "nom": nom,
                        "pin": pin,
                        "actif": actif,
                    }
                )
                _sauvegarder_db_sans_verrou(db, chemin)

            flash(f"Utilisateur « {nom} » ({user_id}) ajouté avec succès.", "success")
            return redirect(url_for("liste_utilisateurs"))

        db = charger_db(chemin)
        return render_template(
            "utilisateurs.html",
            utilisateurs=db["utilisateurs"],
            form_data={"id": "", "nom": "", "actif": True},
        )

    @flask_app.route("/utilisateurs/<user_id>/modifier", methods=["GET", "POST"])
    def modifier_utilisateur(user_id: str) -> Any:

        chemin = _resoudre_chemin_db()

        if request.method == "POST":
            nom = request.form.get("nom", "").strip()
            pin = request.form.get("pin", "").strip()
            actif = _parser_actif_modification(request.form)

            with db_lock:
                db = _charger_db_sans_verrou(chemin)
                utilisateur = next(
                    (u for u in db["utilisateurs"] if str(u.get("id", "")) == user_id),
                    None,
                )
                if utilisateur is None:
                    flash(f"Utilisateur {user_id} introuvable.", "error")
                    return redirect(url_for("liste_utilisateurs"))

                erreur = None
                if not nom:
                    erreur = "Le nom de l'utilisateur est obligatoire."
                elif not est_code_valide(pin):
                    erreur = "Le NIP doit contenir entre 4 et 6 chiffres."

                if erreur is not None:
                    flash(erreur, "error")
                    utilisateur_saisi = {
                        "id": user_id,
                        "nom": nom,
                        "pin": pin,
                        "actif": actif,
                    }
                    return (
                        render_template(
                            "modifier_utilisateur.html",
                            utilisateur=utilisateur_saisi,
                        ),
                        400,
                    )

                utilisateur["nom"] = nom
                utilisateur["pin"] = pin
                utilisateur["actif"] = actif
                _sauvegarder_db_sans_verrou(db, chemin)

            flash(f"Utilisateur {user_id} modifié avec succès.", "success")
            return redirect(url_for("liste_utilisateurs"))

        db = charger_db(chemin)
        utilisateur = next(
            (u for u in db["utilisateurs"] if str(u.get("id", "")) == user_id),
            None,
        )
        if utilisateur is None:
            flash(f"Utilisateur {user_id} introuvable.", "error")
            return redirect(url_for("liste_utilisateurs"))

        return render_template("modifier_utilisateur.html", utilisateur=utilisateur)

    @flask_app.route("/utilisateurs/<user_id>/supprimer", methods=["POST"])
    def supprimer_utilisateur(user_id: str) -> Any:

        chemin = _resoudre_chemin_db()
        with db_lock:
            db = _charger_db_sans_verrou(chemin)
            avant = len(db["utilisateurs"])
            db["utilisateurs"] = [
                u for u in db["utilisateurs"] if str(u.get("id", "")) != user_id
            ]
            supprime = len(db["utilisateurs"]) < avant
            if supprime:
                _sauvegarder_db_sans_verrou(db, chemin)

        if supprime:
            flash(f"Utilisateur {user_id} supprimé.", "success")
        else:
            flash(f"Utilisateur {user_id} introuvable.", "error")
        return redirect(url_for("liste_utilisateurs"))

    @flask_app.route("/api/authentifier", methods=["POST"])
    def api_authentifier() -> Any:
        """Point d'entrée JSON vérifiant les identifiants ``user_id`` et ``pin``."""
        payload = request.get_json(silent=True)
        if payload is None:
            if request.form:
                payload = request.form
            else:
                return (
                    jsonify(
                        {
                            "autorise": False,
                            "message": "Corps JSON invalide (user_id et pin requis).",
                        }
                    ),
                    400,
                )

        if not isinstance(payload, dict) and not hasattr(payload, "get"):
            return (
                jsonify(
                    {
                        "autorise": False,
                        "message": "Corps JSON invalide (objet attendu).",
                    }
                ),
                400,
            )

        user_id = payload.get("user_id") if "user_id" in payload else payload.get("id")
        pin = payload.get("pin")
        autorise, message = verifier_authentification(user_id, pin)
        return jsonify({"autorise": autorise, "message": message}), 200

    return flask_app


app = create_app()


# --- Lancement du client BLE en arriere-plan (--with-ble) ---
def _lancer_thread_ble(db_path: str) -> threading.Thread | None:
    """Démarre le client BLE en tâche de fond sans bloquer ni planter le serveur."""
    try:
        from ble_auth_service import demarrer_service_ble_sync
    except Exception as exc:
        logger.warning(
            "Impossible de charger ble_auth_service (%s) — mode web uniquement.", exc
        )
        return None

    def _cible() -> None:
        try:
            demarrer_service_ble_sync(db_path=db_path)
        except Exception as exc:
            logger.warning(
                "Service BLE arrêté ou adaptateur Bluetooth absent (%s).", exc
            )

    thread = threading.Thread(
        target=_cible, name="ble-auth-client", daemon=True
    )
    thread.start()
    return thread


def main() -> None:
    """Point d'entrée CLI du serveur Flask d'authentification."""
    logging.basicConfig(
        level=logging.INFO,
        format="%(asctime)s [%(levelname)s] %(name)s: %(message)s",
    )

    parser = argparse.ArgumentParser(
        description="Serveur d'authentification Raspberry Pi - Coffre-Fort TP3"
    )
    parser.add_argument("--host", default="0.0.0.0", help="Adresse d'écoute HTTP")
    parser.add_argument("--port", type=int, default=5000, help="Port HTTP (5000)")
    parser.add_argument(
        "--with-ble",
        action="store_true",
        help="Démarre aussi le client BLE (bleak) en arrière-plan",
    )
    parser.add_argument("--debug", action="store_true", help="Mode debug Flask")
    args = parser.parse_args()

    activer_ble = args.with_ble or os.environ.get(
        "COFFRE_ENABLE_BLE", ""
    ).strip().lower() in {"1", "true", "oui", "yes"}

    if activer_ble and (
        not args.debug or os.environ.get("WERKZEUG_RUN_MAIN") == "true"
    ):
        logger.info("Démarrage du thread client BLE en arrière-plan...")
        _lancer_thread_ble(DB_PATH)

    app.run(host=args.host, port=args.port, debug=args.debug)


if __name__ == "__main__":
    main()
