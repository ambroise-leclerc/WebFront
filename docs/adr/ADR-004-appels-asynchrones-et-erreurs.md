# ADR-004 : Des appels asynchrones aux contrats délibérément asymétriques

## Versions

| Version | Date | État | Auteur | Évolution | Révision Git |
| --- | --- | --- | --- | --- | --- |
| 1.0 | 2022-02-06 | Acceptée | Ambroise Leclerc | Décision initiale : appels C++ vers JavaScript sans retour. | [4fd263e](https://github.com/ambroise-leclerc/WebFront/commit/4fd263e4e19598c9b81355ec0de80aa6dda8ecb3) |
| 1.1 | 2022-02-13 | Acceptée | Ambroise Leclerc | Enregistrement de callbacks C++ appelables depuis JavaScript. | [05d0a72](https://github.com/ambroise-leclerc/WebFront/commit/05d0a72ac6a4ccc714eb6d6563ad2dd8cad41c87) |
| 2.0 | 2026-07-20 | Acceptée | Ambroise Leclerc | Résultats asynchrones : futurs C++ et promesses JavaScript, propagation des erreurs. | [481078b](https://github.com/ambroise-leclerc/WebFront/commit/481078ba9a74abf2cd1e30e3dc461ab3a8153403) |
| 2.1 | 2026-07-22 | Acceptée | Ambroise Leclerc | Rejet de ready lors d’un échec initial de connexion. | [64ac000](https://github.com/ambroise-leclerc/WebFront/commit/64ac0006b67f4a3e99983a42a58b1345c0b4e3ab) |
| 2.2 | 2026-07-22 | Acceptée | Ambroise Leclerc | Déduction des signatures des callbacks ordinaires. | [c065a25](https://github.com/ambroise-leclerc/WebFront/commit/c065a25a476b91a6bf2f77214f32c955b779310c) |
| 2.3 | 2026-10-13 | Acceptée | Ambroise Leclerc | Contrat explicite de l’asymétrie et couverture séparée des échecs dans les deux directions. | [aa7457b](https://github.com/ambroise-leclerc/WebFront/commit/aa7457ba98b6cf8109838e98345cfcfaa52d82f0) |
| 2.4 | 2026-10-18 | Acceptée | Ambroise Leclerc | API de senders différée et annulation locale, en complément des futures. | [0657923](https://github.com/ambroise-leclerc/WebFront/commit/0657923697ef697019f2a898754740971e79a79f) |
| 2.5 | 2026-11-05 | Acceptée | Ambroise Leclerc | Erreurs typées : un rejet porte un code (`BridgeError`, `Error.code`) en plus de son message (#458, ADR-020). | [a51449b](https://github.com/ambroise-leclerc/WebFront/commit/a51449b7bf7796c2e23bddacf11af5ce891335a0) |
| 2.6 | 2026-11-05 | Acceptée | Ambroise Leclerc | Réponse différée : un callback `cppFunction` peut renvoyer un sender ou un `ResultTask<R>` (#459, ADR-020). | [c817501](https://github.com/ambroise-leclerc/WebFront/commit/c81750191ff0d1e1e1e8f4b42ee5ef49d0d69d64) |
| 2.7 | 2026-12-04 | Proposée | Ambroise Leclerc | Les arguments et résultats des appels s'étendent aux conteneurs de la bibliothèque standard, à `std::optional`, `std::variant` et `std::expected` (ADR-003 1.20, #757) ; les signatures TypeScript du registre les décrivent. | Branche `757-std-containers` |
| 2.8 | 2026-12-04 | Proposée | Ambroise Leclerc | Délai de réponse optionnel dans les deux sens (`webfront.timeout`), abandon d’un appel JavaScript par `AbortSignal` avec arrêt du `ResultTask` C++, identifiants sur 32 bits (#759, ADR-003 1.22). | Branche `759-call-timeout-cancel` |
| 2.9 | 2026-12-04 | Proposée | Ambroise Leclerc | Troisième forme d’appel de C++ vers la page : un callback rend un `Stream<T>`, lu par `cppStream` (#758). | Branche `758-typed-streams` |
| 2.10 | 2026-12-05 | Proposée | Ambroise Leclerc | Reconnexion à la demande de la page, sans rejeu ; identité de page annoncée à chaque poignée de main (#760). | Branche `760-reconnect` |

## État et chronologie

**Acceptée** jusqu'à la version 2.6. Décision initiale : **2022-02-06** (version 1.0).
Dernière révision : **2026-11-05** (version 2.6).
Le présent texte expose la décision en vigueur ; le tableau retrace ses états antérieurs.

## Contexte

Les premiers appels de C++ vers JavaScript ignoraient le résultat. Une révision de juillet
2026 introduisit les réponses asynchrones ; en octobre, la documentation cessa de présenter
tous les appels comme dépourvus de retour. « Asynchrone » ne dit rien, à lui seul, des
obligations de l’appelant.

## Décision

Que chaque direction et chaque forme d’API conserve son contrat propre :

| API | Contrat |
| --- | --- |
| `webFront.cppFunction(name)(...)` | Toujours une Promise, même pour un callback C++ `void` ; traiter son rejet. |
| `ui.jsFunction(name)(...)` | Envoi sans attente de résultat, seul appel C++ fire-and-forget. |
| `ui.jsFunction<R>(name)(...)` | Appel immédiat renvoyant un `std::future<R>`. |
| `ui.jsFunctionSender<R>(name)(...)` | Sender différé, envoi au démarrage, annulation locale possible. |
| `webFront.ready` | Résolution après l’accusé du handshake WebSocket ; rejet si la connexion initiale échoue ou ferme. |

Fonctions absentes, exceptions de callback, réponses malformées et déconnexions
font échouer le résultat attendu : `future.get()` lève, la Promise rejette, le sender termine en erreur.
Un échec porte un **code** avec son message (ADR-003) : `webfront::BridgeError(code, message)` levée par un callback
rejette la Promise avec un `Error` dont `code` vaut ce code ; une Promise JavaScript rejetée avec un `code` fait lever
`BridgeError` au `get()` du futur et au sender, dont `code()` donne le code. Une exception ordinaire garde son message et
le code générique `webfront.error`. Les codes `webfront.notFound` (fonction absente), `webfront.malformed` (argument ou
résultat mal formé), `webfront.disconnected` (connexion fermée, y compris pour un appel sur un pont non connecté) et
`webfront.cancelled` et `webfront.timeout` (délai dépassé, connexion ouverte) sont réservés à WebFront et distincts de ceux des applications, qui ne peuvent ni les construire
(`std::invalid_argument`) ni les envoyer depuis JavaScript.
Un callback qui renvoie un sender, un `webfront::ResultTask<R>` (`ex::task<R>`) ou `ResultTask<void>`, répond quand il
se termine : la Promise se résout avec la valeur encodée, se rejette s'il échoue (message et code) et, s'il se termine
arrêté sans que l'appel l'ait été, avec `webfront.cancelled`. Le travail est possédé par la portée du serveur et par la
connexion : la fermeture de la connexion demande son arrêt et écarte la réponse tardive sans rien envoyer, l'arrêt de
l'application l'arrête et le joint. La réponse est émise sur le contexte du serveur. Plusieurs appels différés d'une
connexion sont simultanés, chacun identifié par l'identifiant sur 32 bits que choisit JavaScript ; un identifiant déjà en vol est une violation du protocole (les appels du navigateur n'en réutilisent jamais) : à la réception, pour toute
fonction, l'appel est écarté sans être exécuté et sans réponse, car une réponse portant cet identifiant pourrait régler la Promise
du premier appel, et la réponse différée de celui-ci un appel ultérieur qui le réutiliserait. Une exception levée avant le retour du
sender rejette aussitôt.

**Délais et abandon.** Aucun délai par défaut. De JavaScript vers C++, `webFront.cppFunction(nom, {signal, timeout})` et
la propriété `webFront.defaultTimeout` bornent l'attente : au signal, la Promise rejette avec sa raison (`AbortError` par
défaut) ; au délai, avec un `Error` de code `webfront.timeout`. Dans les deux cas le navigateur envoie `cancelCall`, qui
demande l'arrêt de la tâche de cet appel seul : elle ne répond plus. Un callback synchrone déjà lancé va à son terme et sa
réponse est ignorée. Un signal déjà abandonné n'envoie rien. De C++ vers JavaScript, `WebFrontConfig::callTimeout` et
`timeout(d)` sur `jsFunction<R>` ou `jsFunctionSender<R>` font échouer le futur ou le sender avec `webfront.timeout` ; la
fonction JavaScript continue et sa réponse tardive est écartée. L'appel C++ non typé n'a rien à attendre.
Les callbacks enregistrés sont possédés par le stockage de l’application. Les signatures
ordinaires sont déduites ; les lambdas génériques et opérateurs surchargés utilisent
`cppFunction<R, Args...>` explicitement.

**Flux.** Un callback qui rend un `webfront::Stream<T>` envoie une suite ordonnée de valeurs, que la page lit avec
`for await (const v of webFront.cppStream(nom)(...))`. `StreamWriter::write` suspend le producteur tant que la connexion a
plus de `window` trames en attente ; `publish` ne garde que la dernière valeur non envoyée. La fin et l'échec (code de
`BridgeError`) sont ceux de l'appel. Quitter la boucle, un `AbortSignal` ou la déconnexion arrêtent le producteur par son
jeton d'arrêt ; l'arrêt de l'application le joint (ADR-006). La contre-pression porte sur le réseau : les valeurs reçues
qu'une page ne lit pas s'accumulent dans la page, sauf avec `{latest: true}`. Un générateur `co_yield` a été écarté : la
fonction productrice est un `ResultTask<void>` ordinaire qui reçoit l'écrivain, sans nouveau type de coroutine.

**Reconnexion.** La page la demande (`webFront.reconnect`), avec une attente exponentielle bornée et une gigue. Les
appels en cours à la coupure sont rejetés et aucun n'est rejoué. Côté C++, la reconnexion est une nouvelle `UI` ; la page
annonce dans chaque poignée de main une identité tirée à son chargement (`ui.pageId()`), que l'application peut utiliser
pour rattacher son état. C'est une déclaration du client, jamais une autorisation. La preuve d'une vue embarquée est
représentée à chaque poignée de main. Une identité conservée au-delà du rechargement (Web Locks) a été écartée du noyau :
la page qui se recharge repart de zéro.

## Options écartées et motifs

- Rendre tous les appels sans retour : abandonnerait les résultats et erreurs intégrés.
- Bloquer le serveur pour simuler un appel synchrone : peut empêcher la réponse d’être traitée.
- Unifier futures, Promises et senders sous une promesse d’annulation distante : cette garantie
  n’existe pas ; seule l’attente locale des senders est annulable (ADR-006).

## Conséquences

- **Bénéfice :** erreurs et résultats observables sans imposer un seul style C++.
- **Coût accepté :** plusieurs formes d’API et gestion obligatoire des rejets JavaScript.
- **Risque :** sans délai configuré, attente sans fin d’une fonction qui ne répond pas ; il n’existe pas
  d’accusé de livraison par écriture. Une déconnexion termine les appels pendants.

## Prescriptions d’implémentation et de génération de code

- Dans les exemples et tests JS, que toute Promise soit attendue ou interceptée, y compris les appels
  de fonctions C++ `void` et l’échec initial de `ready`.
- Qu’aucune valeur de retour ne soit attribuée à l’appel C++ non typé.
- Que `future.get()` ne bloque pas le thread serveur ; qu’une coroutine prenne en charge toute
  attente qui doive s’y dérouler.
- Que les fonctions enregistrées soient possédées ; qu’aucune référence à un paramètre de
  transfert ne survive à l’enregistrement.
- Tester séparément les échecs C++→JS et JS→C++, sans confondre les deux contrats.

## Sources et vérification

- [API C++](../../include/webfront/WebFront.hpp), [fonctions JS](../../include/webfront/JsFunction.hpp),
  [exécution asynchrone](../ASYNC_EXECUTION.md).
- Tests : [JSFunctionTests](../../test/unit/JSFunctionTests.cpp), [WebLinkTests](../../test/unit/WebLinkTests.cpp),
  [webfront-specs](../../test/web/suite/specs/webfront-specs.mjs).
- Voir [ADR-003](ADR-003-protocole-binaire-et-bornes.md) et [ADR-006](ADR-006-taches-structurees-et-arret.md).
