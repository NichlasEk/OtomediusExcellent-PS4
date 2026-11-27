# Otomedius Excellent

Första titelprofilen använder USA-rippen på Titan.

| Fält | Värde |
| --- | --- |
| Title ID | `4B4E083A` |
| Media ID | `244A2C90` |
| Version | `0.0.0.4` |
| XEX SHA-256 | `8c219e3f5ce77a0efdee8c51f53f40fc33946f48367628ccd77e3c28e7dc3fda` |
| PowerPC-ingång `xstart` | `0x822B8278` |
| Bildens bas och storlek | `0x82000000`, `0x02720000` |
| Kodens bas och storlek | `0x82100000`, `0x00442C04` |

```bash
run=$(scripts/otomedius-codegen.sh rex)
scripts/otomedius-orbis.sh "$run"
```

Ange en alternativ källa med `scripts/otomedius-codegen.sh rex /sökväg/till/default.xex`.
Skriptet verifierar hashen före och efter kopiering. Körningarna hamnar under
Git-ignorerade `private/otomedius-excellent/` och behöver en systemd-användarsession
för tids- och minnesgränserna. Orbis-steget producerar en relokerbar ELF och
`unresolved.txt` för de externa symboler som måste uppfyllas vid app-länkning.

## Verifierat

- ReXGlue genererade 76 C++-filer med PPC-kod. Clang byggde alla 76, plus
  init- och registreringsfilerna, för Orbis/Jaguar. LLD sammanfogade de
  78 objekten och `llvm-nm` bekräftade `xstart`. Listan innehåller 220
  Xbox-importsymboler och 15 andra externa symboler, bland annat MMIO,
  indirekt dispatch och klockan.
- Linux-diagnostiken nådde spelets `xstart` med ReXGlue:s null-GPU och
  öppnade 126 olika spelfiler på Titan skrivskyddat. Testet avslutades
  efter 15 sekunder. Loggen har varningar för XMA och
  `NtQueryInformationFile(XFileXctdCompressionInformation)`.
  Renderad bild och spelbarhet återstår.

## Startdiagnostik på Orbis

Diagnostiken använder 4 GiB reserverad virtuell adressrymd med separata
mappningar för XEX-bilden, funktionsdispatch, PCR, trådstackar och gästheap.
Sonic Unleasheds `platform/ps4/guest_address_space.cpp` är referens för
reservationen och Gears `ps4/export-boot-image.cpp` för att föra över
loaderdata från Linux. Loaderpostens pekare och funktionstabellen sätts
för Orbis. Startvägen har gäst-TLS, dynamisk XAM-uppslagning och Xbox-event
som väntar och signalerar mellan Orbis-trådar. XAM-anropen använder
lokala offlinesvar. Heap- och trådkapaciteten är begränsad till diagnostiken.
Trådarna initierar värdens flyttalsregister via ReXGlue:s `fpscr.InitHost()`.

Använd den lokala, bildlösa ReXGlue-värdappen från första titeltestet och
en Orbis-objektkatalog byggd enligt ovan. Värdappen använder `TitleApp` med
`GetRequirements()` begränsat till `GraphicsFamily::kXenos`.

```bash
obj=$(head -1 build/otomedius-orbis-final.log)
host=private/otomedius-excellent/rex.Bmu7Hn1m/host/build/otomedius_excellent
input=$(scripts/otomedius-capture.sh "$host" "$obj")
scripts/otomedius-boot.sh "$obj" "$input"
```

Byggskriptets första rad är körningens katalog. Kör
`scripts/otomedius-shad.sh KATALOG/app/eboot.bin` från projektroten.
Den privata FSELF-filen innehåller en snapshot av den lokala XEX-bilden.
Inbäddningen kringgår filöppningsfelet för `/app0` i det lokala shadPS4-bygget.
För längre Linux-spår finns `OTOMEDIUS_TRACE_IMPORTS` och
`OTOMEDIUS_TRACE_SKIP`. Den senare tar en kommaseparerad lista med
importnamn inklusive `__imp__`.

I shadPS4 går de första tre arbetstrådarna in i varsin eventväntan.
Fysiska allokeringar får Orbis-direktminne och en separat GPU-adress
som kommandoprocessorn översätter till samma bakomliggande minne.
Spelet sätter upp en primärring på 32 KiB och en adress för läspekaren.

Emulatorskriptet kontrollerar de två första PM4-inskickningarna. Den första
förbrukar 22 ringord med `ME_INIT`, en indirekt lista och en registerväntan.
Den andra förbrukar tre ringord som pekar på flera indirekta listor.
De laddar en 24-ords vertexshader och en 9-ords pixelshader. Kommandoprocessorn
känner igen de båda uppstartsprogrammen på kodhash och fullbordar deras 24
punkter när färg- och djup/stencilskrivning är avstängd. Den publicerar
sedan shaderhändelserna och ringens läspekare.

Spelets grafikavbrott körs med egen gäststack och PCR för CPU 2. Porten
levererar också VBlank-avbrott. `VdSwap` skriver ett 1280 × 720-paket i
spelets kommandobuffert. När D3D länkar nya indirekta listor utan att
skriva ringens skrivpekare, läser porten listornas GPU-adresser och ordantal
från de publicerade deskriptorerna. I shadPS4 når den vägen laddningen av
en 27-ords vertexshader, en 159-ords pixelshader och `PM4_DRAW_INDX` med
färgskrivning aktiverad. Triangelremsan med fyra hörn och den följande
rektangelkopieringen har tomt klippområde. Porten hanterar dessa kommandon
och spelets första bildväxling når VideoOut i shadPS4. Den presenterade
720p-bufferten innehöll noll färgade pixlar. Efter filinläsning och den
första kontrollavläsningen kopierar porten en 1280 × 720-yta från
Xenos EDRAM till spelets textur i grafikminnet. shadPS4 presenterar även
den andra bufferten. Båda buffertarna var svarta. Kopieringen använder
klippområdet, färgkanalernas ordning och Xenos kaklade texturlayout.
Synligt spelinnehåll och styrning under spel återstår.

VideoOut-vägen för `PM4_XE_SWAP` kopierar en 720p RGBA8-yta till två
Orbis-buffertar och avkodar Xenos tiling när ytan använder det. Ett separat
shadPS4-test matade in en egen färgyta och visade sex bildväxlingar, inklusive
återanvändning av båda buffertarna. Skärmdumpen från testet ligger lokalt i
`build/otomedius-videoout-test-window.png`.

Spelet registrerar en XAudio-klient. En Orbis-tråd anropar spelets
mixer och skickar PCM i block om 256 stereosampel vid 48 kHz till AudioOut.
De första verifierade blocken består av tystnad. XMA-avkodning och ljud
i spel återstår.

shadPS4-startskriptet monterar originalrippen under `/otodata`.
Ange en annan ripkatalog med `OTOMEDIUS_GAME_ROOT`. Standardgränsen är
25 sekunder och kan ändras med `OTOMEDIUS_SHAD_SECONDS`.
Xbox-filvägen
`GAME:\` öppnas och läses via den mappningen. Starttestet verifierar
första läsningen av `BLACK.XTX`, följd av fler filer för uppstarten.
En tidigare körning tog sig förbi en eventväntan med `WaitAll`, öppnade
shadPS4:s virtuella handkontroll via Orbis Pad och läste ett neutralt
tillstånd. Det separata shadPS4-testet verifierade även att tangentbordets
`n` går via PlayStation Cross till Xbox A. Knapprespons inne i spelet och
speltest i shadPS4 återstår före konsoltestet.

## Kodgenerering

ReXGlue:s automatiska analys läste 512 poster vid `bctr` på `0x8248500C`.
Den avkodade XEX:en har en bytetabell vid `0x82079FC0`. Nästa tabell
börjar vid `0x82079FD0` och refereras med en separat tabellbas i PPC-koden.
Manifestet anger de 16 målen i originalordning. Post 4 behåller hoppet till
`0x82485118`, som är en egen funktion i `.pdata`. Övriga mål i den första
tabellen är lokala etiketter.

`scripts/otomedius-codegen.sh xenon` kör jämförelsen med XenonAnalyse och
XenonRecomp. XenonAnalyse hittade inga switchtabeller i den här XEX:en.
XenonRecomp producerade källfiler men rapporterade 8 113 instruktioner som
verktyget inte kände igen, bland annat `vslh`, `vsrah` och `stfsu`.
Skriptet rapporterar det som ett misslyckat kodgenereringsprov och sparar loggen.
