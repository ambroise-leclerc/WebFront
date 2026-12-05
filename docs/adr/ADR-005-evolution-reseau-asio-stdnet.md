# ADR-005 : D’ASIO autonome à stdnet : poursuivre le réseau sans attendre la norme

## Versions

| Version | Date | État | Auteur | Évolution | Révision Git |
| --- | --- | --- | --- | --- | --- |
| 1.0 | 2022-01-21 | Acceptée | Ambroise Leclerc | Décision initiale : HTTP et WebSocket sur la lignée ASIO/Networking TS. | [a8bce8c](https://github.com/ambroise-leclerc/WebFront/commit/a8bce8c96767b9c8c75fbaf00a6234121505db34) |
| 1.1 | 2023-02-12 | Acceptée | Ambroise Leclerc | Fournisseur réseau et simulacres pour tester indépendamment des sockets réelles. | [e1c2b5c](https://github.com/ambroise-leclerc/WebFront/commit/e1c2b5c846c4da6a19de7a5ed758cf0a1dfe8195) |
| 1.2 | 2023-05-04 | Acceptée | Ambroise Leclerc | Dépendance Networking TS portée par la cible de bibliothèque. | [8be2994](https://github.com/ambroise-leclerc/WebFront/commit/8be29945fbb390b1db6a8f6f00e1348b698be229) |
| 2.0 | 2026-10-13 | Acceptée | Ambroise Leclerc | Remplacement du moteur réseau Networking TS par stdnet. | [0e8bbc0](https://github.com/ambroise-leclerc/WebFront/commit/0e8bbc0d6035c3d25b9488fb9ed4c9b0d7c08d32) |
| 2.1 | 2026-10-13 | Acceptée | Ambroise Leclerc | Fermeture de l’acceptor et des connexions sur le thread du contexte. | [ad6f0a7](https://github.com/ambroise-leclerc/WebFront/commit/ad6f0a7863b12fb35e0851be5648539618231190) |
| 3.0 | 2026-10-13 | Acceptée | Ambroise Leclerc | HTTP et WebSocket convertis en coroutines attendant les senders réseau. | [1e765ca](https://github.com/ambroise-leclerc/WebFront/commit/1e765ca4275e4cfb9b4e7d68b204ce7d9261582c) |
| 3.1 | 2026-10-16 | Acceptée | Ambroise Leclerc | Centralisation des en-têtes sender avant les macros CEF. | [ca9c35d](https://github.com/ambroise-leclerc/WebFront/commit/ca9c35d2c7a0acb2bc426d4a932cc04b21470a7b) |
| 3.2 | 2026-10-26 | Proposée | Ambroise Leclerc | TCP_NODELAY sur chaque socket acceptée (#379). | [b3227f7](https://github.com/ambroise-leclerc/WebFront/commit/b3227f75876d7002428b170af230194fd2725a93) |
| 3.3 | 2026-12-05 | Proposée | Ambroise Leclerc | Connexions HTTP/1.1 persistantes et bornées, attente d’inactivité par `ResumeAfter` (#765). | — |

## État et chronologie

**Acceptée jusqu’à la version 3.1 ; versions 3.2 et 3.3 proposées.**
Décision initiale : **2022-01-21** (version 1.0).
Dernière révision proposée : **2026-12-05** (version 3.3).
Le présent texte décrit les révisions proposées ; la version 3.1 demeure la référence
intégrée jusqu’à l’intégration et la validation des versions 3.2 et 3.3. Le tableau conserve
les états antérieurs.

## Contexte

Le choix fondateur, vers 2020, consiste à implémenter HTTP et WebSocket au-dessus d’ASIO
standalone, sans dépendance à Boost, dans la perspective où sa lignée fournirait le réseau
de C++23. ASIO est la base de travail disponible ; C++23 est alors la cible anticipée,
pas une norme publiée fournissant déjà ces API. Cette intention est précisée par le fondateur.

Les premières versions conservées dans les branches historiques emploient déjà
`<experimental/net>` et `std::experimental::net` pour HTTP et WebSocket en janvier 2022.
Le code vendored puis `networking-ts-impl` matérialise cette filiation ASIO/Networking TS ;
il faut distinguer cette API expérimentale de l’API `asio::` standalone d’origine et d’un
réseau effectivement entré dans le standard. En 2023, la dépendance est explicitement liée
à la cible de bibliothèque WebFront.

Les reports successifs de la normalisation démentirent cette attente. Le
fondateur situe le passage à stdnet dans le contexte du nouveau report du réseau à l’horizon
C++29. Le projet choisit alors de progresser avec un backend fondé sur les senders, plutôt
que d’attendre une nouvelle échéance. Cet horizon explique le choix de WebFront ; il ne
constitue pas une garantie d’adoption ou de compatibilité future par WG21.

En octobre 2026, stdnet supplanta le fournisseur Networking TS ; HTTP et WebSocket
adoptèrent ensuite les coroutines. Le flux réseau retrouva ainsi son ordre logique, sans
que les tests exigeassent des sockets réelles. Le contrat ci-dessous découle de cette
migration ; il ne décrit pas l’implémentation ASIO initiale.

## Décision

Que le réseau demeure une dépendance injectée. `networking::TCPStdnet` adapte les opérations
`Accept`, `Receive`, `Send` de stdnet ; les mocks fournissent le même contrat. Les boucles HTTP
et WebSocket sont des `networking::Task` qui attendent les senders du provider.

Que `TCPStdnet::Accept` active `stdnet::ip::tcp_no_delay(true)` avant de livrer
chaque socket acceptée au serveur HTTP. L’option reste active après l’upgrade
WebSocket : un message envoyé par un callback ne doit pas retenir son
`functionReturn` en attendant un ACK retardé. Le réglage est une optimisation de latence : un échec de `set_option` (macOS répond
`EINVAL` pour une connexion que le pair a déjà réinitialisée) n'est pas un échec
d'acceptation. La socket est livrée quand même et sa première lecture ou écriture
signale la connexion fermée (#628) ; ce chemin n'est pas couvert par un test de
régression dédié, faute de moyen déterministe de provoquer l'erreur.
Les mocks ne transportant aucun paquet peuvent ignorer cette option ; aucune
opération supplémentaire n’est imposée au contrat des providers.

Que le vocabulaire des senders passe par `networking::ex = ::stdnet::ex`. Le choix de stdexec
aujourd’hui, puis éventuellement de `std::execution`, appartient à stdnet. C++23 reste le
standard du projet ; il n’existe pas ici de réseau fourni directement par la bibliothèque
standard C++.

Que les en-têtes des senders soient centralisés dans `networking/SenderHeaders.hpp`, inclus
avant CEF : ses macros peuvent casser les attributs des en-têtes stdexec. Les requêtes d’arrêt peuvent venir
d’un autre thread, mais les opérations réseau se dénouent sur le thread du contexte.

### Connexions persistantes (version 3.3)

Une connexion HTTP/1.1 répond à une requête après l’autre, sans pipelining ni encodage
`chunked`. Elle n’est conservée que si la requête n’a laissé aucun octet non lu, si la réponse
a réussi et annonce sa longueur, et si les bornes (`KeepAliveOptions` : attente d’inactivité,
requêtes par connexion, connexions inactives) le permettent. L’attente est bornée par
`ResumeAfter` et annulée par le stop token du serveur ([ADR-006](ADR-006-taches-structurees-et-arret.md)) ;
un provider sans `ResumeAfter` ferme après chaque réponse. La première requête d’une
connexion reste sans délai de lecture : un navigateur ouvre des connexions d’avance.

## Options écartées et motifs

- **ASIO standalone puis Networking TS : choix initial, aujourd’hui remplacé comme backend
  actif.** Il permettait de développer sans attendre le réseau C++23 envisagé. Les reports
  successifs et l’évolution du modèle asynchrone ont conduit au choix stdnet.
- **Attendre un réseau standard C++29 : non retenu pour poursuivre WebFront.** Une échéance
  de standardisation ne fournit ni implémentation immédiate ni garantie d’API pour le projet.
- **stdnet : choix actuel.** Il fournit des opérations réseau compatibles avec le modèle
  sender retenu sans faire passer ses API pour des fonctions déjà standardisées.
- Coder directement les sockets ou stdexec dans les couches HTTP et bridge : contournerait
  la frontière d’injection et couplerait les tests à une implémentation.
- Fermer les objets I/O depuis le thread demandant l’arrêt : contraire au modèle de durée de
  vie retenu et aux corrections de courses de fermeture.

## Conséquences

- **Bénéfice :** flux séquentiels lisibles et tests déterministes des transitions réseau.
- **Coût accepté :** dépendance à stdnet et au support sender de sa chaîne d’outils.
- **Risque :** durée de vie d’opérations suspendues et incompatibilités de macros ; joindre les
  scopes avant destruction et maintenir la couverture d’inclusion CEF.

## Prescriptions d’implémentation et de génération de code

- Préserver la frontière du provider lors d’un changement de backend ; ne pas remettre ASIO,
  `std::experimental::net` ou `stdnet` directement dans le code applicatif ou le codec.
- Que les commentaires distinguent l’ambition historique C++23, le moteur réseau effectivement
  employé et l’horizon C++29 ; qu’ils ne présentent pas stdnet comme un futur standard acquis.
- Utiliser le provider et ses senders pour les nouvelles opérations, sans ajouter une boucle
  réseau concurrente ou une seconde infrastructure de callbacks détachés.
- Ne pas appeler `close()` sur une socket depuis un callback d’arrêt exécuté ailleurs.
- Conserver les données utilisées par un sender jusqu’à sa terminaison.
- Utiliser les mocks pour échecs d’acceptation, annulations et lectures fragmentées ; conserver
  un test réel de destruction pour valider aussi le backend stdnet.

## Sources et vérification

- Précisions du fondateur : choix ASIO standalone
  vers 2020, anticipation C++23 et motivation du passage à stdnet face aux reports vers C++29.
- [WG21 P1792R0 (2019)](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2019/p1792r0.html) :
  filiation du modèle d’opérations asynchrones Asio vers la Networking TS.
- [WG21 P2453R0 (2022)](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2022/p2453r0.html) :
  résultats des consultations de 2021 sur les modèles asynchrones et le réseau.
- [P4100R1 (WG21, 2026)](https://www.open-std.org/jtc1/sc22/wg21/docs/papers/2026/p4100r1.pdf) :
  document d’information sur une démarche de réseau pour C++29 ; il éclaire l’horizon des
  travaux sans présumer d’une adoption.
- [Provider stdnet](../../include/webfront/networking/TCPNetworkingStdnet.hpp),
  [tâches](../../include/webfront/networking/Tasks.hpp), [en-têtes sender](../../include/webfront/networking/SenderHeaders.hpp).
- Tests : [StdnetShutdownTests](../../test/unit/StdnetShutdownTests.cpp),
  [HTTPServerTests](../../test/unit/HTTPServerTests.cpp), [CEFMacrosTests](../../test/unit/CEFMacrosTests.cpp).
- Voir [ADR-006](ADR-006-taches-structurees-et-arret.md).
