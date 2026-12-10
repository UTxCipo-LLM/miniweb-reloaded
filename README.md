# MiniWeb Reloaded

Versione aggiornata di **[MiniWeb](https://sourceforge.net/projects/miniweb/)**, il piccolissimo web server in C di **Stanley Huang** (basata su SVN r208).
Serve per mettere a disposizione dei file (firmware, configurazioni, immagini…) ai dispositivi di una rete locale, anche senza internet, con un semplice `miniweb.exe`.

**Download per Windows (64 bit):** vai su [Releases](../../releases/latest) e scarica `MiniWeb-Reloaded-win64.zip`. Scompatta e avvia `miniweb.exe`.

## Novità rispetto a MiniWeb originale

### Scelta dell'interfaccia di rete
All'avvio compare l'elenco delle interfacce attive e si sceglie su quale mettersi in ascolto:

```
  0) Tutte le interfacce (0.0.0.0)
  1) 192.168.1.10     Ethernet
  2) 127.0.0.1        Loopback Pseudo-Interface 1
  Scegli l'interfaccia su cui mettere in ascolto il server [0-2, Invio = 0]:
```

Per non dover scegliere ogni volta (es. in un collegamento):

| Opzione | Significato |
|---|---|
| `-i 1` | usa l'interfaccia n. 1 dell'elenco |
| `-i 192.168.1.10` | usa l'interfaccia con questo indirizzo |
| `-i all` | tutte le interfacce |
| `-I` | mostra l'elenco delle interfacce ed esce |
| `-p 8080` | porta (predefinita 8000) |
| `-x` | non permettere di eliminare i file dalla pagina |
| `-h` | tutte le opzioni |

### Caricamento file dalla pagina web
Aprendo l'indirizzo del server nel browser si trascinano i file nel riquadro (o si clicca per sceglierli). Ogni file ha la sua barra di avanzamento e a fine caricamento compare nell'elenco con il link completo, pronto per i dispositivi (wget, curl, browser…), per esempio `http://192.168.1.10:8000/files/firmware_v2.bin`.

- I file finiscono in `htdocs\files` accanto all'eseguibile (si possono anche copiare a mano).
- I nomi vengono resi "sicuri" (solo lettere, numeri, `.`, `-`, `_`); se il nome esiste già il nuovo file diventa `nome_1.ext`, `nome_2.ext`…
- La pagina non usa nessuna risorsa esterna: funziona su reti senza internet. L'elenco si aggiorna da solo ogni 10 secondi.
- Piccola API JSON usata dalla pagina: `/api/files`, `/api/upload`, `/api/delete`, `/api/info`.

### Correzioni
- **Sicurezza:** chiuso un *path traversal*: un indirizzo come `/~C:/Windows/win.ini` permetteva di leggere qualsiasi file del PC. Bloccato anche `/%2e%2e/`.
- Upload multipart riscritto: quello originale si bloccava e non salvava nulla, e su Windows creava i file in sola lettura.
- I caricamenti interrotti non lasciano file a metà (si scrive su un `.part` rinominato solo a upload completo).
- Gestito `Expect: 100-continue` (curl e altri client).
- Corretti un errore di link (`_mwDecodeCharacter` inline) e alcuni cast puntatore/intero che rompevano la build a 64 bit.
- `Content-Length` fino a 4 GB nei download.

## Compilare

| Dove | Comando |
|---|---|
| Linux | `make` |
| Windows, da Linux (serve mingw-w64) | `make win` |
| Windows con MinGW | `make WINDIR=1` |

Nota: se la porta 8000 è già occupata da un altro programma si sceglie un'altra porta con `-p`; al primo avvio Windows chiede se consentire l'accesso alla rete (consenti almeno le reti private).

## Licenza e crediti

MiniWeb è © 2005-2013 **Stanley Huang** ed è distribuito su SourceForge con licenza **GNU Library General Public License v2** (LGPLv2): il testo è in [LICENSE](LICENSE).
Alcuni file accessori (`crc32.*`, `httpclient.*`, `processpil.*`), che non fanno parte dell'eseguibile `miniweb`, riportano nell'intestazione la GNU GPL v2: il testo è in [COPYING.GPL-2](COPYING.GPL-2).
Le modifiche di MiniWeb Reloaded sono distribuite con le stesse licenze. Grazie a Stanley Huang per il progetto originale.

---

## English

**MiniWeb Reloaded** is an updated fork of [MiniWeb](https://sourceforge.net/projects/miniweb/) by Stanley Huang (based on SVN r208), a tiny C web server handy for serving files to devices on an offline LAN.

What's new:
- **Network interface selection** at start-up (interactive menu), or with `-i <number|IP|all>`; `-I` lists the interfaces.
- **File upload from the web page** (drag & drop, progress bars) into `htdocs/files`, with a list of ready-to-copy download links and a small JSON API. No external resources, works offline.
- **Fixes:** a path traversal hole (`/~C:/...` could read any file on the PC; `/%2e%2e/` is blocked too), a rewritten multipart upload parser, atomic uploads via `.part` files, `Expect: 100-continue`, 64-bit build fixes, downloads up to 4 GB.

Windows 64-bit binaries are on the [Releases](../../releases/latest) page. Build with `make` (Linux) or `make win` (mingw-w64 cross-compile).

License: LGPLv2 as the original MiniWeb ([LICENSE](LICENSE)); a few auxiliary files carry GPLv2 headers ([COPYING.GPL-2](COPYING.GPL-2)).
