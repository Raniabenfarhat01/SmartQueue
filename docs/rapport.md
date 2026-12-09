# SmartQueue (Version 3, C + raylib) — Rapport technique

## 1. Objectif

La version 2 exposait la logique C à travers un serveur web (CivetWeb,
SQLite, libsodium) et des pages HTML/CSS/JavaScript. Le module impose une
application **en C pur avec des bibliothèques C** : la version 3 garde toute
la logique métier en C et remplace le serveur et les pages web par une
**application de bureau raylib**. SQLite et libsodium sont remplacés par du
code C du projet : un fichier de données texte (`db.c`) et le hachage
PBKDF2-HMAC-SHA256 (`sha256.c`). La seule bibliothèque externe est
**raylib 5.5** (fournie dans `lib/`).

Le panneau « Connexion » de la version 2 ne fonctionnait pas chez
l'utilisateur. Le code de connexion lui-même (`auth.c`, `routes.c`,
`app.js`) ne comportait pas d'erreur évidente : la connexion dépendait du
cookie de session, de HTTPS (`COOKIE_SECURE=1` dans l'image Docker) et des
bibliothèques de développement SQLite/libsodium à installer. Dans la version
3, il n'y a plus de serveur, de cookie, ni de dépendance à installer :
l'écran de connexion appelle directement `auth_login()`.

## 2. Architecture

```
 ┌──────────────────────── smartqueue (C99 + raylib) ─────────────────────┐
 │ main.c     configuration (fichier + variables d'environnement),        │
 │            ouverture du fichier de données et du journal               │
 │ gui.c      écrans : connexion / inscription, client, tableau de bord   │
 │ ui.c       boutons, champs de saisie, défilement, polices, et pilote   │
 │            de tests de l'interface (scénarios SQ_UI_SCRIPT)            │
 │ auth.c     comptes, PBKDF2-HMAC-SHA256, limitation des tentatives      │
 │ sha256.c   SHA-256, HMAC, PBKDF2, aléa système, comparaison constante  │
 │ service.c  règles métier : rôles, propriété, workflow du guichet       │
 │ queue.c    file FIFO en liste chaînée + calculs (position,       ┐     │
 │            attente, alertes)                                     │     │
 │ avl.c      arbre AVL (alertes déjà affichées par ticket)         │ purs│
 │ search.c   recherche linéaire, dichotomique, par sous-chaîne     │     │
 │ ticket.c   statuts et machine à états                            ┘     │
 │ fileio.c   fichier de configuration, journal, export CSV               │
 │ db.c       fichier de données texte, écriture atomique, verrou         │
 │ compat.c   différences Linux / Windows                                 │
 └────────────────────────────────────────────────────────────────────────┘
```

### Choix principaux

| Choix | Raison |
|---|---|
| **raylib** (bibliothèque C, statique dans `lib/`) | fenêtre, dessin 2D, clavier/souris, police TTF, son : tout en C, sans dépendance à installer |
| **Interface en mode immédiat** (`ui.c`) | chaque image, les écrans redessinent les widgets à partir de l'état du programme ; pas d'arbre de widgets à synchroniser |
| **Police DejaVu Sans** (`assets/`) | la police par défaut de raylib n'a pas les accents (é, è, à, ç, —, …) |
| **Fichier de données texte** au lieu de SQLite | aucune bibliothèque externe ; format lisible ; même interface `db.h`, donc `service.c` et les tests n'ont pas changé |
| **Écriture atomique + fichier verrou** | chaque modification : verrou `<fichier>.lock`, relecture, modification, écriture de `<fichier>.tmp` puis `rename` ; un crash ne laisse jamais un fichier à moitié écrit |
| **Numéro de génération** dans l'en-tête du fichier | chaque fenêtre relit le fichier dès qu'une autre l'a modifié : plusieurs fenêtres (guichet, clients) restent synchronisées « en direct » |
| **Mises à jour conditionnelles** (`db_ticket_set_status(from, to)`) | une transition n'est appliquée que si le statut n'a pas changé entre-temps (autre fenêtre), sinon `SQ_ERR_CONFLICT` |
| **PBKDF2-HMAC-SHA256** (100 000 itérations, sel aléatoire de 16 octets) | hachage lent standard (RFC 8018), écrit en C et vérifié par les vecteurs de test officiels |
| **Logique pure séparée** | `queue.c` et `ticket.c` n'utilisent ni raylib ni fichiers : ils sont testés au terminal (`test_queue`) |

## 3. Structures de données

### Fichier de données (`DB_PATH`, `src/db.c`)

Une ligne par enregistrement, champs séparés par une tabulation, le texte
libre en dernier :

```
SQDB 1 <génération> <prochain_id_utilisateur> <prochain_id_service> <prochain_id_ticket>
U  <id> <rôle> <hachage>  <e-mail>
S  <id> <id_propriétaire> <durée_moyenne> <dernier_numéro> <nom>
T  <id> <id_service> <id_client> <numéro> <statut> <créé> <début> <fin>
```

Les contraintes de l'ancien schéma SQL sont vérifiées par `db.c` :

* e-mail unique sans tenir compte de la casse, rôle `client` ou `service` ;
* un seul service par compte service ;
* numéros consécutifs par service (`last_number + 1`) ;
* un seul ticket actif (*En attente*, *En cours d'appel*, *En cours de
  traitement*) par client et par service.

La position et l'attente ne sont **jamais stockées** : elles sont recalculées à
chaque lecture à partir des tickets actifs, ce qui les garde toujours exactes.

### En mémoire (C)

```c
typedef enum { TS_WAITING, TS_CALLED, TS_IN_SERVICE,
               TS_DONE, TS_CANCELLED, TS_ABSENT, TS_INVALID } ticket_status;

typedef struct { int64_t id, service_id, client_id, number;
                 ticket_status status;
                 int64_t created_at, started_at, ended_at; } Ticket;

typedef struct { int position, ahead; double wait_minutes;
                 alert_level alert; } TicketView;
```

* `db.c` garde les utilisateurs, services et tickets dans trois **tableaux
  dynamiques** (`realloc` avec doublement de capacité).
* La file d'un service est un **tableau dynamique de `Ticket`** (tickets
  actifs triés par numéro). Les fonctions de `queue.c` travaillent sur ce
  tableau sans supposer qu'il est trié :
  * `queue_people_ahead` : nombre de tickets *En attente* de numéro inférieur ;
  * `queue_next_fifo` : ticket *En attente* de plus petit numéro ;
  * `queue_current` : ticket *En cours d'appel* ou *En cours de traitement*
    (un seul guichet) ;
  * `queue_estimated_wait` : `N_devant × D_moyenne` ;
  * `queue_alert_level` : niveau d'alerte ;
  * `queue_new_average` : moyenne cumulée des durées réelles.
* Les tickets *En attente* sont chaînés dans une **file FIFO en liste
  chaînée** (`WaitQueue`, `queue.c`) : c'est elle qui donne le prochain
  ticket à appeler et les positions (voir § 5).
* L'écran client garde un **arbre AVL** « ticket → dernier niveau d'alerte
  affiché », pour n'afficher (et ne faire sonner) chaque alerte qu'une fois.
* `auth.c` garde une **table fixe de 128 entrées** pour la limitation des
  tentatives de connexion par e-mail.

### Machine à états (`ticket.c`)

```
En attente ──appel──► En cours d'appel ──début──► En cours de traitement ──fin──► Terminé
    │                        │
    └─annulation─► Annulé    └─absence─► Absent
```

Toute autre transition est refusée (`ticket_can_transition`, puis
`db_ticket_set_status(id, ancien, nouveau)`), et les boutons correspondants
sont désactivés dans l'interface.

### Flux d'une mise à jour « en direct »

1. Une fenêtre modifie la file (prise, annulation, appel, début, fin,
   absence) : `db.c` écrit le fichier et incrémente la génération.
2. Deux fois par seconde, chaque écran recharge ses données ; `db_lock()`
   compare la génération du fichier à celle en mémoire et relit le fichier
   s'il a changé.
3. L'écran client recalcule position, attente et niveau d'alerte ; si le
   niveau a augmenté (arbre AVL), il affiche le bandeau et émet un bip
   (1, 2 ou 3 bips selon le niveau).

## 4. Sécurité et fiabilité

* Mots de passe : PBKDF2-HMAC-SHA256, 100 000 itérations, sel aléatoire
  (`/dev/urandom`, `rand_s` sous Windows), format autodescriptif
  `pbkdf2-sha256$itérations$sel$hachage` ; comparaison en temps constant ;
  vérification factice quand l'e-mail n'existe pas (même durée).
* Code d'activation pour créer un compte **service** (`SERVICE_ACTIVATION_CODE`),
  comparé en temps constant ; s'il n'est pas configuré, aucun code n'est demandé.
* À chaque action : vérification du **rôle** et de la **propriété** du
  ticket ou du service (`service.c`), même si l'interface masque déjà le bouton.
* Entrées bornées : e-mail ≤ 254, mot de passe 8–128, nom de service 1–100
  sans caractère de contrôle, recherche par numéro limitée aux chiffres.
* Limitation : 5 échecs pour un e-mail → blocage 15 min.
* Robustesse : chaque `malloc`/`realloc` et chaque écriture de fichier est
  vérifié ; fichier de données invalide, dossier inexistant ou journal
  impossible à ouvrir ne provoquent pas de plantage. AddressSanitizer et
  UBSan sont propres sur les tests unitaires **et** sur le scénario complet de
  l'interface.

## 5. Exigences du module de programmation

Le cahier des charges du module impose quatre éléments. Chacun est utilisé
par l'application elle-même (pas de code « de démonstration ») et testé.

### 5.1 Au moins deux structures de données

| Structure | Fichier | Rôle dans SmartQueue | Opérations (complexité) |
|---|---|---|---|
| **File FIFO en liste chaînée** (`WaitQueue` / `WaitNode`) | `src/queue.c` | file d'attente d'un service : tête = prochain appelé | `wq_enqueue` O(1) en queue, `wq_dequeue`/`wq_front` O(1) en tête, `wq_remove` O(n) (annulation), `wq_position` O(n), `wq_insert_sorted` O(1) si les numéros arrivent dans l'ordre |
| **Arbre AVL** (`AvlTree` / `AvlNode`) | `src/avl.c` | dans `gui.c`, mémorise pour chaque ticket le niveau d'alerte déjà affiché (2 devant → 1 devant → c'est votre tour) | `avl_put`, `avl_get`, `avl_remove` en O(log n) grâce aux rotations |
| **Tableaux dynamiques** (`malloc`/`realloc`) | `src/db.c`, `src/service.c` | utilisateurs, services, tickets en mémoire ; listes renvoyées aux écrans | ajout amorti O(1), accès O(1) |
| **Buffer circulaire** | `src/fileio.c` (`journal_read_service`) | garder les 20 dernières lignes du journal d'un service en lisant le fichier une seule fois | écriture O(1), mémoire bornée |
| **Table fixe** | `src/auth.c` | compteur d'échecs de connexion par e-mail | 128 entrées, recyclage de la plus ancienne |

```c
typedef struct WaitNode {           /* src/queue.c */
    Ticket ticket;
    struct WaitNode *next;
} WaitNode;
typedef struct { WaitNode *head, *tail; size_t size; } WaitQueue;
```

La liste chaînée est réellement utilisée : `svc_call_next` (`src/service.c`)
construit la file avec `wq_build` puis appelle `wq_front` ; `svc_service_views`
parcourt la liste une seule fois pour attribuer les positions de tous les
clients (O(n log n) au lieu de O(n²)).

**Pourquoi un AVL et pas un simple arbre binaire de recherche ?** Les
identifiants de tickets sont croissants. Insérés dans un ABR classique, ils
formeraient une branche unique (une liste) et la recherche deviendrait O(n).
Les rotations de l'AVL (`rotate_left`, `rotate_right`, `rebalance`) gardent la
hauteur ≤ 1,44 log₂ n : le test insère 1 000 clés croissantes et vérifie une
hauteur ≤ 15, ainsi que l'ordre et l'équilibre de chaque nœud.

### 5.2 Pointeurs et gestion de la mémoire

* **Allocation dynamique** partout où la taille n'est pas connue :
  `malloc`/`calloc`/`realloc`/`free`, chaque retour vérifié (`NULL` → erreur
  propre, jamais de plantage).
* **Nœuds chaînés** : `wq_enqueue` alloue un `WaitNode`, `wq_dequeue`,
  `wq_remove` et `wq_free` le libèrent ; `wq_remove` utilise un **pointeur de
  pointeur** (`WaitNode **link`) pour supprimer un nœud sans cas particulier
  pour la tête.
* **Arbre** : `insert`/`erase` récursifs renvoient la nouvelle racine du
  sous-arbre ; `avl_free` libère en parcours postfixe.
* **Tableau de tableaux** : `char (*lines)[SQ_JOURNAL_LINE]` alloué d'un bloc
  pour le buffer circulaire.
* **Pointeurs de fonctions** : `ticket_list` (`db.c`) reçoit un filtre
  (`f_active`, `f_history`, `f_client`…) et une fonction de comparaison pour
  `qsort` (`cmp_number`, `cmp_recent`…).
* **Durée de vie des pointeurs** : une action dans l'interface recharge les
  données ; l'écran copie donc ce dont il a besoin avant l'action (bug
  d'utilisation après libération trouvé par AddressSanitizer et corrigé dans
  `draw_counter` et `draw_services_panel`).
* **Règles de propriété** documentées dans les en-têtes (« free() » : c'est
  l'appelant qui libère).

### 5.3 Entrées / sorties sur fichiers

| Fichier | Sens | Fonctions | Utilisation |
|---|---|---|---|
| **Fichier de données** `smartqueue.db` (`DB_PATH`) | lecture + écriture | `load` (`fgets`, découpage sur tabulation), `save` (`fprintf` dans `.tmp` puis `rename`), verrou `.lock` (`open(O_CREAT\|O_EXCL)`) | comptes, services, tickets ; partagé par plusieurs fenêtres |
| **Fichier de configuration** `smartqueue.conf` (`CONFIG_PATH`) | lecture | `config_load` (`fopen`, `fgets`, analyse `CLÉ = valeur`, commentaires `#`) | lu au démarrage par `main.c` ; exemple fourni : `smartqueue.conf.example` |
| **Journal d'activité** `smartqueue.log` (`LOG_PATH`) | écriture (ajout) | `journal_open` (`fopen "a"`), `journal_log` (`fprintf` + `fflush`), `journal_close` | chaque action : compte créé, connexion, ticket pris / appelé / commencé / terminé / absent / annulé, export |
| **Journal** (relecture) | lecture | `journal_read_service` (`fgets` + buffer circulaire) | panneau « Activité récente » du tableau de bord |
| **Export CSV** | écriture | `csv_write_tickets` (séparateur `;`, guillemets, BOM UTF-8, protection contre l'injection de formules) | bouton « Exporter CSV » → `EXPORT_DIR/export_service_<id>_<date>.csv` |
| **Police** `assets/DejaVuSans*.ttf` | lecture | `LoadFontEx` (raylib) | texte avec accents |
| **Scénarios de test** `tests/*.txt` | lecture | `script_load` (`ui.c`) | tests automatiques de l'interface |
| **Jeu de test** `tests/data/tickets_100.csv` | lecture | `load_dataset` (`tests/test_db.c`) | test des 100 tickets |

Un fichier manquant ou illisible n'arrête jamais l'application : configuration
absente = valeurs par défaut, journal impossible à ouvrir = avertissement,
police absente = police par défaut de raylib.

### 5.4 Algorithmes de recherche

| Algorithme | Fonction | Complexité | Utilisation |
|---|---|---|---|
| **Recherche linéaire** | `search_linear_by_id` (`src/search.c`) | O(n) | retrouver un ticket par identifiant dans un tableau non trié par id (`queue_people_ahead`, `queue_compute_view`) |
| **Recherche dichotomique** | `search_binary_by_number` | O(log n) | tableau trié par numéro : « Rechercher un ticket » sur le tableau de bord (`svc_find_by_number`) et association nœud de liste → case du tableau dans `svc_service_views` |
| **Recherche de sous-chaîne** (insensible à la casse) | `search_contains_ci`, `search_services` | O(n·m) | champ « Rechercher un service » de l'écran client |
| **Recherche dans un arbre** | `avl_get` (`src/avl.c`) | O(log n) | niveau d'alerte déjà affiché pour un ticket |
| **Parcours de liste** | `wq_position` | O(n) | position d'un ticket dans la file chaînée |

```c
long search_binary_by_number(const Ticket *t, size_t n, int64_t number)
{
    size_t lo = 0, hi = n;                 /* intervalle [lo, hi) */
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;   /* pas de débordement */
        if (t[mid].number == number) return (long)mid;
        if (t[mid].number < number) lo = mid + 1; else hi = mid;
    }
    return -1;
}
```

### 5.5 Tests

| Commande | Contenu | Résultat |
|---|---|---|
| `make unit` | `test_queue` (file chaînée, AVL, recherches, formules), `test_db` (100 tickets, 4 connexions × 25 tickets en parallèle sur le même fichier, workflow FIFO, permissions, services indépendants, persistance, chemins invalides), `test_fileio` (configuration, journal, CSV), `test_auth` (SHA-256 / HMAC / PBKDF2 contre les vecteurs FIPS 180-4, RFC 4231 et RFC 7914 ; inscription, connexion, limitation) | 1 092 vérifications, 0 échec |
| `make guitest` | la vraie fenêtre pilotée par `tests/gui_scenario.txt` : erreurs de connexion, inscription service + client, e-mail en double, 3 tickets, appel / début / fin / absent, recherche, export CSV, journal, renommage, alerte « Vous êtes le prochain », annulation avec confirmation, blocage après 5 échecs ; captures d'écran | 182 étapes, 0 échec |
| `make synctest` | deux fenêtres en même temps sur le même fichier : le guichet appelle, la fenêtre du client affiche « C'est votre tour » puis « Ticket terminé » | 2 × 0 échec |
| `make asan` | tests unitaires avec AddressSanitizer + UBSan | propre |
| GitHub Actions | compilation Linux et Windows, tests unitaires sous Linux **et sous Windows**, tests de l'interface sur écran virtuel, archives prêtes à l'emploi | à chaque `push` |

## 6. Bilan fonctionnel (exigence par exigence)

| EF | Priorité | Exigence | Mise en œuvre | Validation |
|---|---|---|---|---|
| EF-01 | Obligatoire | Numéro unique et consécutif par service, ajout en fin de file | `db_ticket_create` sous verrou : relecture, `last_number + 1` | `test_hundred_tickets`, `test_concurrent_numbers` (4 connexions × 25 → 1..100 sans doublon), `guitest` (N° 1, 2, 3) |
| EF-02 | Obligatoire | Appel strictement FIFO, annulés exclus | `queue_next_fifo`, `wq_front` | `test_fifo`, `guitest` |
| EF-03 | Obligatoire | Numéro, position, personnes devant, toujours exacts | recalcul à chaque lecture (`queue_compute_view`) | `test_wait_formula`, `test_fifo_workflow`, `guitest` |
| EF-04 | Obligatoire | Attente = N_devant × D_moyenne | `queue_estimated_wait` | `test_wait_formula`, `guitest` (2 × 5 = 10 min) |
| EF-05 | Obligatoire | Alerte à 2 devant, 1 devant, puis « c'est votre tour » | `queue_alert_level` + AVL dans `gui.c`, bandeau + bips | `test_alert_thresholds`, `guitest`, `synctest` |
| EF-06 | Obligatoire | Annulation d'un ticket en attente après confirmation | `svc_cancel`, bouton « Annuler le ticket » puis « Oui, annuler » | `test_fifo_workflow`, `guitest` |
| EF-07 | Obligatoire | Après chaque appel / annulation, tout est recalculé | rechargement après chaque action et toutes les 0,5 s | `synctest` |
| EF-08 | Obligatoire | Appel → début → fin, transitions contrôlées | `ticket_can_transition` + mise à jour conditionnelle, boutons désactivés | `test_transitions`, `guitest` |
| EF-09 | Important | Tableau de bord : file active, ticket au guichet, historique | `draw_service` | `test_independent_services`, `guitest` |
| EF-10 | Obligatoire | Persistance après redémarrage | fichier de données, écriture atomique | `test_persistence`, `test_register_login` |
| EF-11 | Important | Marquer absent un client appelé, libérer le guichet | `svc_absent` | `test_fifo_workflow`, `guitest` |
| EF-12 | Souhaitable | D_moyenne recalculée à partir des durées réelles ; 5 min par défaut | `queue_new_average` | `test_average`, `test_fifo_workflow` |
| EF-13 | Obligatoire | Comptes Client / Service, e-mail unique, persistants | `auth_register`, code d'activation pour les services | `test_register_login`, `guitest` |
| EF-14 | Obligatoire | Connexion / déconnexion, mauvais mot de passe refusé, interface par rôle | `auth_login`, écran selon le rôle | `test_register_login`, `guitest` |
| EF-15 | Obligatoire | Le client choisit un service avant de prendre un ticket | liste des services + recherche | `guitest` |
| EF-16 | Obligatoire | Files indépendantes par service | numérotation et moyenne par service | `test_independent_services` |

## 7. Limites et pistes d'évolution

* Les alertes n'arrivent que si la fenêtre du client est ouverte.
* Un seul guichet par service et un seul service par compte service.
* L'estimation n'inclut pas le temps restant du client au guichet (formule
  imposée par le cahier des charges).
* Les fenêtres partagent un **fichier local** : elles doivent tourner sur la
  même machine (ou sur un dossier partagé fiable). Le fichier entier est
  réécrit à chaque action, ce qui convient à quelques milliers de tickets.
* La limitation des tentatives de connexion est en mémoire, par fenêtre, et
  repart de zéro au redémarrage.
* Versions fournies : Windows et Linux 64 bits (bibliothèques raylib
  fournies dans `lib/`). macOS et ARM ne sont pas pris en charge.
