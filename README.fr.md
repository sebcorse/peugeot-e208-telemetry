[English](README.md) · **Français**

# Boîtier de télémétrie Peugeot e-208 / e-2008 pour Home Assistant

<img src="docs/images/box-and-plug.jpg" width="340" align="right" alt="Le boîtier ouvert et sa fiche OBD">

**Un petit boîtier branché sur la prise OBD de la voiture. Il envoie le niveau de la batterie et la position à votre
propre Home Assistant, par la 4G, où que soit la voiture. Il ne fait qu'écouter la voiture, il vit sur son propre accu, et
il se met à jour à distance.**

Le boîtier télématique d'origine d'une e-2008 de 2020 est devenu muet, et l'application officielle avec lui. Ce projet
redonne ce qui manquait le plus : où en est la batterie, et où est la voiture.

**Tous les essais ont été faits sur cette e-2008.** L'e-208 est construite sur la même base et montre les mêmes trames. Le
boîtier devrait y marcher aussi, mais personne n'a encore essayé :
[est-ce la même voiture que la vôtre ?](#est-ce-la-même-voiture-que-la-vôtre-)

> **À vos risques et périls.** Ce boîtier reste branché sur le 12 V permanent d'une voiture et contient un accu
> lithium-ion : une erreur peut mettre le feu ou perturber la voiture. Il a été construit pour une seule voiture, et essayé
> sur elle seule. Il ne remplace pas l'appel d'urgence (eCall). Ce projet n'a aucun lien avec Peugeot, Stellantis ou LilyGO.

<br clear="right">

Seule cette page est en français : les guides, le code et ses commentaires sont en anglais.

- [Ce qu'il apporte](#ce-quil-apporte)
- [Comment ça marche](#comment-ça-marche)
- [Est-ce la même voiture que la vôtre ?](#est-ce-la-même-voiture-que-la-vôtre-)
- [Ce qu'il faut](#ce-quil-faut)
- [Le construire](#le-construire)
- [Dans ce dépôt](#dans-ce-dépôt)
- [Limites connues](#limites-connues)
- [Remerciements](#remerciements)
- [Licence](#licence)

## Ce qu'il apporte

![La carte des trajets dans Home Assistant, avec des trajets inventés](docs/images/trips-card-fr.jpg)

- **La voiture dans Home Assistant :** niveau de la batterie, position, kilométrage, températures extérieure et de la
  batterie, tension du 12 V, estimation de la santé de la batterie.
- **Ses trajets sur une carte,** jour par jour, dessinés sur les routes par un serveur à vous. Les positions restent chez
  vous : seul le fond de carte vient d'Internet.
- **Des nouvelles quand il se passe quelque chose :** un rapport quand la voiture démarre, s'arrête, part de la maison ou y
  revient, environ toutes les dix minutes sur la route, et toutes les six heures quand elle est garée.
- **Un boîtier qu'on oublie :** la voiture recharge son accu chaque fois qu'elle est allumée, et une voiture garée ne
  devrait pas le vider avant 55 jours environ. Les nouvelles versions arrivent par la 4G. Si l'une d'elles n'arrive pas à
  envoyer son premier rapport, elle est annulée toute seule.
- **Un petit forfait suffit :** 7 à 11 Mo par mois.

## Comment ça marche

```mermaid
flowchart LR
    CAN["Voiture<br/>bus CAN, prise OBD"] -- "écoute seule" --> BOX["Boîtier<br/>ESP32, 4G, GPS"]
    BOX -- "HTTPS par la 4G" --> WEB["Votre serveur<br/>nginx"]
    WEB -- webhook --> HA["Home Assistant<br/>et MQTT"]
    HA --> UI["Capteurs<br/>et carte des trajets"]
```

Le boîtier dort. Une fois par minute, il se réveille et écoute la voiture une fraction de seconde. Si rien n'a changé, il se
rendort. Sinon, il cherche sa position, envoie un petit rapport, et regarde si une mise à jour l'attend. Tant que la
voiture est allumée, il reste éveillé et suit le trajet.

Il ne décode que ce dont il a besoin pour décider : la voiture est-elle allumée, et où en est sa batterie. Les autres
valeurs voyagent en trames brutes, et c'est Home Assistant qui les décode. Pour en corriger une, on change un modèle dans
Home Assistant, pas le boîtier.

**Il ne peut pas agir sur la voiture.** Le fil d'émission de son module CAN n'est pas branché. Il n'y a donc pas de
commande à distance, et aucun risque d'envoyer un mauvais ordre.

En détail : [le programme, étape par étape](docs/firmware.md) (en anglais).

## Est-ce la même voiture que la vôtre ?

Il a été fait pour une Peugeot **e-2008** de 2020, 50 kWh, conduite à gauche, et essayé sur cette voiture seulement.

- **e-208 :** même base, même batterie. Ses propriétaires y ont trouvé
  [les mêmes trames](docs/can-frames.md#other-cars). Cela devrait marcher, mais personne n'a encore essayé.
- **Corsa-e, Mokka-e, ë-C4, e-Doblò :** pareil, d'après ce que leurs propriétaires ont publié.
- **Voitures plus récentes du groupe :** cela dépend. Certaines ne montrent presque rien sur la prise OBD.
- **Une autre marque :** [trois endroits](docs/firmware.md#source-files) dépendent de cette voiture : le décodage du niveau
  de batterie, la liste des trames envoyées, et les modèles de Home Assistant. Le reste peut resservir.

Avant d'acheter quoi que ce soit, écoutez votre prise OBD, voiture sur READY, avec un adaptateur qui montre les trames
brutes, en écoute seule, et cherchez `5C3` : le boîtier en a besoin ([ce que dit la voiture](docs/can-frames.md)).
N'utilisez pas d'application de diagnostic : sur des voitures récentes du groupe, des adaptateurs qui envoient des requêtes
ont déclenché des [alertes](docs/hardware.md#why-it-is-wired-this-way).

Les fichiers et les entités s'appellent `e2008`, du nom de la voiture d'origine. Ce sont les mêmes pour une e-208.

## Ce qu'il faut

| | |
|---|---|
| **Les pièces, environ 100&nbsp;€** | Une carte LilyGO T-A7670G (ESP32, 4G, GPS), un accu 18650, un module CAN, un convertisseur 5 V, un câble OBD, un fusible : [la liste complète](docs/hardware.md#parts) |
| **Une carte SIM** | Avec des données 4G, le plus petit forfait |
| **Des outils** | Un fer à souder, un multimètre, une petite alimentation 12 V, une imprimante 3D ou un service d'impression |
| **À la maison** | Home Assistant avec un serveur MQTT, joignable en HTTPS depuis Internet |
| **Sur votre ordinateur** | [PlatformIO](https://platformio.org/) |

## Le construire

| <img src="docs/images/board-top.jpg" alt="La carte LilyGO"> | <img src="docs/images/base-wired.jpg" alt="Le fond du boîtier, câblé"> | <img src="docs/images/box-open.jpg" alt="Le boîtier ouvert, carte en place"> |
|---|---|---|
| La carte | Le fond, câblé | La carte en place |

Le boîtier des photos n'a pas de fusible : le porte-fusible prenait trop de place. Mettez-en un dans le vôtre, un petit s'il
le faut : [le fusible](docs/hardware.md#preparing-the-parts).

1. **Réunir et mesurer les pièces :** [liste et schéma](docs/hardware.md).
2. **Imprimer le boîtier :** [deux pièces](enclosure/README.md), sans supports ni vis.
3. **Préparer l'autre bout :** [Home Assistant](docs/home-assistant.md), et [un serveur web](server/README.md) si vous n'en
   avez pas.
4. **Remplir vos réglages,** et essayer la carte seule : [le programme](docs/firmware.md#build-and-flash),
   [premier essai](docs/hardware.md#checks-on-the-bench).
5. **Le câbler et le mettre dans son boîtier :** [montage](docs/hardware.md#assembly). Les autres essais se font en chemin.
6. **Le brancher dans la voiture.** Ensuite, [les mises à jour arrivent par la 4G](docs/updates.md).

Avant l'étape 6, vérifiez qu'un vrai rapport arrive dans Home Assistant, et qu'une mise à jour arrive au boîtier. Si l'APN,
une adresse ou le certificat est faux, rien ne passe, et on ne peut pas le corriger à distance.

Le boîtier enregistre où va la voiture. Prévenez les personnes qui la conduisent.

## Dans ce dépôt

```
docs/            les guides : matériel, programme, Home Assistant, mises à jour, trames CAN
enclosure/       le boîtier imprimé : fichiers STL et leur source en Python
src/, include/   le programme (PlatformIO, Arduino-ESP32)
lib/             ses décisions, en C++ simple, testées sur ordinateur
test/            les tests : pio test -e native
ha/              la configuration Home Assistant et la carte des trajets
server/          des exemples : nginx pour les rapports et les mises à jour, OSRM pour les routes
tools/           publier une mise à jour, suivre les essais du modem
```

Votre LilyGO T-A7670 redémarre quand son modem s'allume ? Voyez
[comment allumer le modem sans redémarrer l'ESP32](docs/modem-soft-start.md). C'est utile en dehors de ce projet.

## Limites connues

- **Pas de niveau de batterie quand la voiture charge verrouillée,** très probablement parce que le boîtier ne peut pas
  [accuser réception](docs/can-frames.md#why-nothing-comes-from-a-locked-charge) de ce que dit la voiture. Home Assistant peut
  [l'estimer](docs/home-assistant.md#state-of-charge-while-charging) d'après l'énergie donnée par une borne.
- **Le début d'un trajet manque :** le boîtier met jusqu'à une minute à s'apercevoir que la voiture est réveillée, puis il
  doit trouver sa position. La carte dessine cette partie en pointillés.
- **L'accu du boîtier est chargé sans contrôle de la température.** Un accu lithium-ion ne doit pas être chargé sous 0 °C, ni
  au-dessus de 45 °C, et aucune trame donnant la température de l'habitacle n'a encore été trouvée.
- **Certains chiffres sont calculés, pas mesurés :** les 55 jours d'autonomie et la consommation en veille.
- **Certaines situations ne se sont pas encore présentées :** la recharge de secours sur le 12 V d'une voiture garée, et
  l'allumage du modem après des heures dans le froid.
- **La santé de la batterie est une estimation,** étalonnée sur une seule voiture. Avec les chiffres publiés pour
  [trois autres](docs/can-frames.md#state-of-health), dont une e-208, elle tombe juste à un point près.
- **Les mises à jour ne sont pas signées.** Qui peut écrire dans le dossier de votre serveur décide de ce que fait le
  boîtier.

## Remerciements

- Les impulsions qui permettent au modem de démarrer sur l'accu viennent de Rikests, dans
  [le ticket 61 de LilyGO](https://github.com/Xinyuan-LilyGO/LilyGo-Modem-Series/issues/61#issuecomment-1944129536).
- Beaucoup de trames CAN ont été comprises par les contributeurs
  d'[Open Vehicle Monitoring System](https://github.com/openvehicles/Open-Vehicle-Monitoring-System-3/issues/719),
  Synovialbasher en tête. Les autres sont cités dans [docs/can-frames.md](docs/can-frames.md).
- Bibliothèques : [TinyGSM de LilyGO](https://github.com/lewisxhe/TinyGSM),
  [TinyGPSPlus](https://github.com/mikalhart/TinyGPSPlus), [PubSubClient](https://github.com/knolleary/pubsubclient),
  [Leaflet](https://leafletjs.com/).
- Routes : [OSRM](https://project-osrm.org/) et les contributeurs
  d'[OpenStreetMap](https://www.openstreetmap.org/copyright). Fond de carte par défaut : [IGN](https://www.ign.fr/).

## Licence

Copyright (C) 2026 sebcorse. Ce programme est un logiciel libre, distribué sous la licence publique générale GNU (GPL),
version 3 ou, à votre choix, toute version ultérieure. Le texte qui fait foi est dans [LICENSE](LICENSE).

Leaflet, copié dans `ha/www/e2008/leaflet`, garde sa propre licence BSD à 2 clauses.
