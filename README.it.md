<img src="icon.png" width="64" align="left" alt="">

# Tailscale per RenkuOS

[English](README.md) · Italiano · [日本語](README.ja.md) · [한국어](README.ko.md)

Un port non ufficiale di Tailscale per RenkuOS (Haiku): il demone
`tailscaled`, la CLI `tailscale` e **R Tailscale**, una finestra nativa per
usarli. Non affiliato a Tailscale Inc.

![R Tailscale connesso, su RenkuOS arm64](docs/rtailscale.png)

## Installazione con pkgman

| Sistema | Comandi |
| --- | --- |
| arm64 | `pkgman add-repo https://pkgman.rainygirl.com/arm64`<br>`pkgman install renkuos_rtailscale` |
| x86_64 | `pkgman add-repo https://pkgman.rainygirl.com/x86_64`<br>`pkgman install renkuos_rtailscale` |
| x86 a 32 bit (x86_gcc2) | `pkgman add-repo https://pkgman.rainygirl.com/x86_gcc2`<br>`pkgman install renkuos_rtailscale_x86` |

Se `pkgman add-repo` fallisce con `Operation not supported`, il network kit di
quel sistema è stato compilato senza TLS (le immagini RenkuOS arm64 lo hanno);
usa `http://` invece di `https://` nell'indirizzo.

Il pacchetto installa `tailscale`, `tailscaled`, R Tailscale (in Deskbar ->
Applications), un'icona di Tailscale nel vassoio della Deskbar e un job di
launch che avvia il servizio all'accesso. L'installazione avvia subito il
servizio e mette l'icona nel vassoio, senza riavviare; anche R Tailscale
avvia il servizio se lo trova fermo.

Il servizio viene tenuto in funzione: se il demone si ferma viene riavviato,
con attese sempre più lunghe finché continua a fallire (una notifica dopo
cinque fallimenti rapidi di fila), e quando la rete cambia - il Wi-Fi che
torna, un nuovo indirizzo - un nodo che non si adegua da solo viene
riavviato, e così si ricollega. Un nodo che hai disconnesso resta
disconnesso.

## Icona nel vassoio

L'icona accanto all'orologio è un riquadro scuro di tre per tre punti con un
distintivo per lo stato: verde connesso, blu in connessione, ambra serve
l'accesso, rosso con una barra il servizio non è in esecuzione (i punti si
scuriscono). Un nodo disconnesso è un riquadro grigio senza distintivo. Il
suggerimento mostra l'IP di questo dispositivo nella tailnet, il suo nome e
la tailnet. Un clic apre **Connect**/**Disconnect**, **Sign in** (apre la
pagina di accesso), **Copy IP**, **Open admin console** e R Tailscale. **Remove
from Deskbar** la toglie per sempre; per rimetterla esegui `RTailscaleTray`
(in `/boot/system/apps`).

Su ogni architettura (arm64, x86_64 e, dalla revisione 6 del suo pacchetto,
x86 a 32 bit) il servizio usa un'interfaccia TUN: ogni programma raggiunge
la tailnet direttamente e i nomi MagicDNS vengono risolti in tutto il
sistema; per questo il `resolv.conf` di sistema viene sostituito mentre il
servizio è in esecuzione. La tailnet si raggiunge in IPv4; IPv6 richiede uno
stack di rete di Haiku con una correzione non ancora presente nelle immagini
pubblicate. Il servizio segue da solo i cambiamenti di rete (un collegamento
via cavo o Wi-Fi che cade e ritorna); su x86 a 32 bit il launcher riavvia
invece il demone quando cambia l'indirizzo. I dettagli e il comportamento
alternativo sono in [docs/PORTING.md](docs/PORTING.md#using-it).

Lì si trovano anche il server Tailscale SSH (`tailscale up --ssh`), come
annunciare subnet route e offrire questa macchina come exit node, e come usare
un altro dispositivo come exit node (`tailscale set --exit-node=<nome>`).

Oppure con un solo comando, che sceglie da sé il repository per l'architettura ([come funziona](https://github.com/rainygirl/renkuos-rappmarket/blob/main/README.it.md)):

```sh
curl -fsSL https://raw.githubusercontent.com/rainygirl/renkuos-rappmarket/main/install.sh | sh -s -- renkuos_rtailscale
```

## Accesso

Apri **R Tailscale** da Deskbar -> Applications e premi **Sign in**. Mostra il
link di accesso e lo apre nel browser; il link si può aprire anche da un altro
dispositivo.

## Taildrop

Si possono inviare file agli altri dispositivi del tailnet e riceverne.

- **Invio**: trascina i file da Tracker su un dispositivo nell'elenco di R
  Tailscale, oppure seleziona un dispositivo e premi **Send file…**. I file
  lasciati sulla finestra di R Tailscale o passati da riga di comando
  aspettano che si scelga un dispositivo. Dal Terminale:
  `RTailscale --send DISPOSITIVO FILE...` (il dispositivo per nome, nome
  MagicDNS o indirizzo), oppure `tailscale file cp FILE DISPOSITIVO:` di
  Tailscale.
- **Ricezione**: i file inviati a questo dispositivo finiscono in
  `~/Downloads` e una notifica lo segnala; cliccandola si apre il file. Per
  usare un'altra cartella, scrivila sulla prima riga di
  `~/config/settings/tailscale/taildrop-folder`.

Taildrop deve essere permesso dal tailnet (lo è in modo predefinito) e
funziona tra dispositivi dello stesso utente.

## Installazione da un checkout

Senza pacchetto, da un checkout in cui `dist/<arch>/` è già compilato:

```sh
./install.sh                 # in ~/config/non-packaged; --uninstall lo rimuove
```

## Disinstallazione

```sh
pkgman uninstall renkuos_rtailscale
```

Su x86 a 32 bit il pacchetto da rimuovere è `renkuos_rtailscale_x86`.

Rimuovere o aggiornare il pacchetto ferma prima il servizio in esecuzione
(un aggiornamento poi avvia quello nuovo), così nessun vecchio demone resta
attivo fino al riavvio successivo.

## x86 a 32 bit

Il pacchetto a 32 bit è `renkuos_rtailscale_x86`. Il demone e la CLI vengono da
un port separato e molto più grande, con il suo launcher (`tailscale-haiku`),
le sue istruzioni di compilazione e le sue note: vedi [`i386/`](i386/). Dalla
revisione 6 ha quello che hanno i pacchetti a 64 bit: l'interfaccia TUN, il
server Tailscale SSH, le subnet route e gli exit node. Dalla revisione 7 si
collega anche direttamente agli altri dispositivi via UDP, come i pacchetti a
64 bit, e usa i relay DERP solo dove non trova un percorso diretto. Dalla
revisione 8 ha anche Taildrop.

## Uso dell'IA

Parti di R Tailscale sono state sviluppate con l'aiuto di strumenti di programmazione basati sull'IA (Claude di Anthropic). Tutto il codice è stato rivisto e testato dall'autore.
