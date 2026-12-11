# Otomedius Excellent — PS4 Static Recompilation (EutherPort)

**Apothic TECH presents** — a static Xbox 360 → PlayStation 4 recompilation of **Otomedius Excellent (USA)** with a 100% zero-copyright **EutherPort** browser installer.

## Screenshots

| Stage 1 (3D City Gameplay) | Stage 1 (Warp-In) | Intro FMV |
| :---: | :---: | :---: |
| ![Stage 1 City](docs/screenshots/stage1-city.png) | ![Stage 1 Warp-In](docs/screenshots/stage1-warp.png) | ![Intro FMV](docs/screenshots/intro.png) |

## Quick Start (PS4 Release)

1. Download **`Otomedius-EutherPort.pkg`** (`EPRT00061`) from the [GitHub Releases](https://github.com/NichlasEk/OtomediusExcellent-PS4/releases) page and install it on your PS4.
2. Launch **Otomedius-EutherPort** on your PS4 — a LAN URL and QR code will appear on your TV.
3. Open that URL in a PC browser on the same local network and select your own legal **Otomedius Excellent (USA)** Xbox 360 `.iso` (or extracted game folder).
4. Your browser lifts PowerPC → C++, compiles all 77 units, links `eboot.bin` locally in WebAssembly, streams your game data to `/data/otomedius/`, and assembles **`/data/pkg/EutherPort-Otomedius.pkg`** (`OTMD00001`) on the PS4.
5. Install **`EutherPort-Otomedius.pkg`** via Package Installer and play!

See [eutherport/README.md](eutherport/README.md) for the full zero-copyright architecture and build instructions.

---

## Development & Build Notes

Porten byggs i [XenonReComp](https://github.com/NichlasEk/XenonReComp). Klona huvudrepot med `--recurse-submodules` och kör kommandona nedan från dess rot.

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

Orbis-steget bygger gästkoden med `-O1`. För diagnostik kan du sätta
`OTOMEDIUS_PPC_OPT=0` när du kör `scripts/otomedius-orbis.sh`.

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
  Linux-körningen med Vulkan visade också Konami-logotypen.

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

Emulatorskriptet kontrollerar de två första PM4-inskickningarna. Kommandotråden kan konsumera båda i samma omgång. Den första
förbrukar 22 ringord med `ME_INIT`, en indirekt lista och en registerväntan.
Den andra förbrukar tre ringord som pekar på flera indirekta listor.
De laddar en 24-ords vertexshader och en 9-ords pixelshader. Kommandoprocessorn
känner igen de båda uppstartsprogrammen på kodhash och fullbordar deras 24
punkter när färg- och djup/stencilskrivning är avstängd. Den publicerar
sedan shaderhändelserna och ringens läspekare.

Spelets grafikavbrott körs med egen gäststack och PCR för CPU 2. Porten
levererar också VBlank-avbrott. `VdSwap` skriver ett 1280 × 720-paket i
spelets kommandobuffert. Spelets D3D-tråd läser kommandolistor via Xboxens
okachade fönster vid `0xc0000000`. Stora fysiska allokeringar mappas till
samma Orbis-minne i båda adressfönstren. D3D-tråden meddelar därefter
kommandoprocessorn via ringens skrivpekare. Om en ny inskickning kommer
medan den förra behandlas tömmer konsumenten ringen fram till den senaste
skrivpekaren.

I shadPS4 ritar den vägen uppstartsrektanglar med fyra sampel per pixel,
skriver djup och stencil och kopierar kaklade färg- och djupytor ur EDRAM.
De tre första 1280 × 720-buffertarna var svarta. Den fjärde innehöll
276 340 pixlar med färgdata och visade spelets ESRB-skylt under intoningen.
Porten passerar sedan 700 presenterade bilder och visar den röda Konami-logotypen.
Lokala skärmdumpar från shadPS4 ligger i `build/otomedius-shad-esrb.png` och
`build/otomedius-shad-konami.png`.
Spritevägen samplar RGBA8 och BC1/BC2/BC3, använder vertexfärg, alfatest
och blandning i EDRAM. Styrning inne på en bana och speltempo återstår att verifiera.
Med den optimerade PPC-koden kom första färgade bilden efter cirka nio sekunder.
Under Konami-skärmen läste spelet en Start-tryckning (`0010`) och därefter
släppet (`0000`) via shadPS4. Spelet öppnade sedan `SEQ_OP/op_000.wmv`
och avkodade filmens tre åttabitarsplan. Renderaren kör filmens YUV-till-RGB-
omvandling med spelets shaderkonstanter och presenterar stjärnhimlen över
VideoOut. En skärmdump finns i `build/otomedius-shad-intro.png`. Start under
filmen fick uppspelningen att avslutas och filmtrådarna att stängas ned.
shadPS4 visade spelets titellogotyp efteråt. Fönsterbilderna
`build/otomedius-shad-film.png` och `build/otomedius-shad-title.png`
visar en filmruta respektive titelskärmen.
Vid första starten med tom sparmapp valde testet A i spardialogen. Spelet
skrev 7 740 byte till `setting/setting.bin` och visade ”Save complete.”
Skärmdumpen finns lokalt i `build/otomedius-shad-save-complete.png`.
Vid omstart öppnade spelet sparfilen igen. Efter bekräftelse av offlineläget
visades Aoba Anoas laddningsbild och huvudmenyn med Game Mode markerat.
A öppnade Game Mode och menyn Level Select med Practice, Easy, Normal och Expert.
Efter valet av Normal gick det att välja Aoba Anoa och hennes vapen.
När vapenvalet bekräftades sparade spelet den första upplåsningen i den lokala
profilen och började läsa effektfilerna för första banan. JPEG-läsarens felväg använder Xbox-körmiljöns
`setjmp` och `longjmp`. Manifestet identifierar båda funktionerna så att
ReXGlue återställer PPC-register och Orbis-anropsstack tillsammans.
I shadPS4 öppnades 187 olika effektfiler och fiendemodeller för banan.
I shadPS4 slutförde mesh-renderaren anropet med 3 660 index, vertexshader
`1639c29e6440a3d3` och pixelshader `fb09318d7970ff0e`. Alla 1 220 trianglar
låg utanför klippvolymen i det anropet. Pixelshaderutdata är därför ännu
overifierade. Vid nästa anrop, med 651 index, körde renderaren vertexshader
`50f856c61cce2fc8` och pixelshader `ea58fc1478f6e859`. Alla 217 trianglar
passerade klippvolymens första test och shaderparet använde texturplats 0.
Den första versionen visade enbart Aobas HUD efter laddningsbilden. En GPU-spårning
visade att huvudscenen redan hade kopierats från EDRAM till en 1280×720-textur.
Det efterföljande helskärmspasset behandlade texturdeskriptorn som tom trots
att den pekade på den kopierade bilden. Porten läser nu den ytan och texturen
för det diffusa banmaterialet. I shadPS4 syns en animerad, delvis texturerad
figur mot en grå bakgrund bakom HUD:en. Delar av modellen och miljön saknas.
Helskärmspasset använder mittprovet. Kantutjämning och bloom återstår.

Skärmdumpen ligger lokalt i `build/otomedius-shad-stage-small.png`. Mellan
bild 1740 och 1800 gick det 126,2 sekunder (0,48 bilder/s). Det tidigare
HUD-testet tog 133,4 sekunder för samma bildnummer. Flygning och skott
återstår att verifiera. Vapenvalets tidigare 3D-test gav cirka 1–1,5 bilder/s.
Skärmdumpar ligger i `build/otomedius-shad-main-menu.png`,
`build/otomedius-shad-level-select.png` och `build/otomedius-shad-weapon-select.png`.
Xbox-timrarna och frågorna om lokala användarprivilegier har också körts.
Som referens visar ReXGlue med Vulkan på Linux spelets uppstartslogotyp
med samma lokala rip.

VideoOut-vägen för `PM4_XE_SWAP` kopierar en 720p RGBA8-yta till två
Orbis-buffertar och avkodar Xenos tiling när ytan använder det. Ett separat
shadPS4-test matade in en egen färgyta och visade sex bildväxlingar, inklusive
återanvändning av båda buffertarna. Skärmdumpen från testet ligger lokalt i
`build/otomedius-videoout-test-window.png`.

Spelet registrerar en XAudio-klient. En Orbis-tråd anropar spelets
mixer och skickar PCM i block om 256 stereosampel vid 48 kHz till AudioOut.
Under uppstarten är de första blocken tysta. I en körning med menyval gav två
klienter senare en mätbar signal. En separat inspelning av just den körningens
shadPS4-ljudström gav sex sekunder ljud i `build/otomedius-shad-audio.wav`.
Samtliga 3 054 ljudposter i rippens 51 XACT-wavebanker anger PCM, även
de som ligger under katalogen `XMA`. Ljud under flygning återstår att verifiera.

shadPS4-startskriptet monterar originalrippen under `/otodata`.
Ange en annan ripkatalog med `OTOMEDIUS_GAME_ROOT`. Standardgränsen är
25 sekunder och kan ändras med `OTOMEDIUS_SHAD_SECONDS`. För manuell
provkörning använder du `scripts/otomedius-shad.sh --play KATALOG/app/eboot.bin`.
Fönstret hålls öppet tills du stänger det eller spelet stannar. Utan sökväg
använder `--play` den lokala testversionen i `private/otomedius-excellent/play/`.
Xbox-filvägen
`GAME:\` öppnas och läses via den mappningen. Starttestet verifierar
första läsningen av `BLACK.XTX`, följd av fler filer för uppstarten.
En tidigare körning tog sig förbi en eventväntan med `WaitAll`, öppnade
shadPS4:s virtuella handkontroll via Orbis Pad och läste ett neutralt
tillstånd. Det separata shadPS4-testet verifierade även att tangentbordets
`n` går via PlayStation Cross till Xbox A. Knapprespons inne i spelet och
speltest i shadPS4 återstår före konsoltestet.

Ett lokalt regressionstest kontrollerar färginterpolering, texturfiltrering,
djup/stencil och kopieringen från EDRAM med kända pixelvärden. Kör från repots rot
efter att ReXGlue har byggts.

```sh
clang++ -std=c++23 -I.deps/rexglue-sdk/include -Ibuild/tools/rex/include \
  -I.deps/rexglue-sdk/thirdparty/spdlog/include -I.deps/rexglue-sdk/thirdparty/simde \
  titles/otomedius-excellent/render-test.cpp -o build/otomedius-render-test
build/otomedius-render-test
```

Ett separat test ritar två trianglar som delar kant och kontrollerar perspektiv,
omvänt djup och båda färgmålen.

```sh
src=.deps/rexglue-sdk/src
clang++ -std=c++23 -DREX_PHYSICAL_OFFSET_IN_CODE=0 -fsanitize=address,undefined \
  -I"$src" -I.deps/rexglue-sdk/include -Ibuild/tools/rex/include \
  -I.deps/rexglue-sdk/thirdparty/spdlog/include -I.deps/rexglue-sdk/thirdparty/simde \
  titles/otomedius-excellent/mesh-test.cpp "$src/xenos/format.cpp" -o build/otomedius-mesh-test
build/otomedius-mesh-test
```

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
