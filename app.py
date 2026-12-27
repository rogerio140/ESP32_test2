# -*- coding: utf-8 -*-
"""
Aplicação Flask - Painel ESP32 (EngLife)
Serve a interface index.html desta mesma pasta e funciona tanto localmente
(python app.py) quanto em produção (gunicorn app:app no Render).
"""

import os
from flask import Flask, jsonify, send_from_directory

BASE_DIR = os.path.dirname(os.path.abspath(__file__))

app = Flask(__name__)


@app.route("/")
def index():
    """Serve o painel HTML localizado na mesma pasta do projeto"""
    return send_from_directory(BASE_DIR, "index.html")


@app.route("/health")
def health():
    """Verificação de saúde para monitoramento / Render"""
    return jsonify({"status": "ok", "app": "esp32_painel_local"}), 200


if __name__ == "__main__":
    port = int(os.environ.get("PORT", 5000))
    app.run(host="0.0.0.0", port=port, debug=True)
