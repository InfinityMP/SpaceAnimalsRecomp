#!/usr/bin/env python3
"""Mises à jour et adresse du fork (launcher/maj.py), sans réseau : les archives d'anarqz et d'InfinityMP sont prises,
celles d'ailleurs refusées, et la seconde adresse n'est interrogée que si la première répond 404.

  python essai_maj_depots.py
"""
import os
import sys
import urllib.error

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "launcher"))
import maj   # noqa: E402

H = "ab" * 32


def release(depot, nom="SpaceAnimalsRecomp-9.0.0-update.zip"):
    return {"tag_name": "v9.0.0", "assets": [
        {"name": nom, "browser_download_url": f"https://github.com/{depot}/releases/download/v9.0.0/{nom}", "digest": "sha256:" + H}]}


def reponses(table):
    vues = []

    def lire(url, delai):
        vues.append(url.split("/repos/")[1].split("/releases")[0])
        r = table[vues[-1]]
        if isinstance(r, int):
            raise urllib.error.HTTPError(url, r, "essai", {}, None)
        return r
    maj.lire_json = lire
    return vues


for depot in ("anarqz/SpaceAnimalsRecomp", "InfinityMP/SpaceAnimalsRecomp", "infinitymp/spaceanimalsrecomp"):
    rel = release(depot)
    assert maj.empreinte_attendue(rel, maj.asset_maj(rel)) == H, depot
for depot in ("autre/SpaceAnimalsRecomp", "InfinityMP/SpaceAnimalsRecomp-x", "anarqz/autre"):
    assert maj.asset_maj(release(depot)) is None, depot
ailleurs = release("anarqz/SpaceAnimalsRecomp")
ailleurs["assets"][0]["browser_download_url"] = "https://github.com.example/anarqz/SpaceAnimalsRecomp/releases/download/x-update.zip"
assert maj.asset_maj(ailleurs) is None

A, B = maj.DEPOTS
vues = reponses({A: release(B)})   # transféré : l'ancienne adresse redirige, les archives portent la nouvelle
assert maj.asset_maj(maj.derniere_release()) and vues == [A]
vues = reponses({A: 404, B: release(B)})
assert maj.asset_maj(maj.derniere_release()) and vues == [A, B]
for table, attendues in (({A: 403}, [A]), ({A: 404, B: 404}, [A, B])):
    vues = reponses(table)
    try:
        maj.derniere_release()
    except urllib.error.HTTPError:
        assert vues == attendues
    else:
        raise AssertionError(table)
print("essai_maj_depots : OK")
