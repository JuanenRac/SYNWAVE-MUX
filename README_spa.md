<!-- =============================================================================
SYNWAVE-MUX
Copyright (C) JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
GPL-3.0-or-later - see LICENSE
============================================================================= -->

<p align="center">
  <img src="images/SYNWAVE_BANNER.svg" alt="SYNWAVE-MUX banner" width="100%">
</p>

# SYNWAVE-MUX

<p align="center">
  <a href="README.md">English</a> |
  <b>Español</b> |
  <a href="README_deu.md">Deutsch</a> |
  <a href="README_fra.md">Français</a> |
  <a href="README_ita.md">Italiano</a> |
  <a href="README_jpn.md">日本語</a> |
  <a href="README_zho.md">简体中文</a> |
  <a href="README_por.md">Português</a>
</p>

**Multiplexación según cada estándar de difusión, para FM y DAB.**

<p align="center">
  <img src="https://img.shields.io/badge/License-GPL%203.0--or--later-D90429.svg" alt="GPL-3.0-or-later">
  <img src="https://img.shields.io/badge/Language-C%2B%2B20-5E656E.svg" alt="Language: C++20">
  <img src="https://img.shields.io/badge/Version-0.1.2-D90429.svg" alt="Version: 0.1.2">
  <img src="https://img.shields.io/badge/Maturity-scaffolding-0B0B0D.svg" alt="Maturity: scaffolding">
</p>

---

**Estado real:** Este repositorio está en una fase inicial. Solo está implementado lo que se indica abajo y nada se ha probado en hardware real de SYNWAVE.

---

## 📋 De un vistazo

| | |
|---|---|
| Versión | `0.1.2` |
| Madurez | Fase inicial |
| Tecnología | C++20 |
| Destino | Linux en el módulo de cómputo |
| Licencia | GPL-3.0-or-later |
| Pruebas | 38 (`ctest`) |

## 📡 Qué es

Multiplexación según cada estándar de difusión, para FM y DAB.

SYNWAVE es un proyecto de transmisor y excitador digital FM (87-108 MHz) y DAB (174-230 MHz) con salida RF de bajo nivel para amplificadores externos. Son objetivos de diseño, no cifras medidas.

## 🧩 Arquitectura

<p align="center">
  <img src="images/architecture.svg" alt="Arquitectura" width="100%">
</p>

Toma las tramas de SYNWAVE-ENCODER. SYNWAVE-MUX genera el compuesto FM y los datos RDS; el OFDM del DAB se generará en la FPGA, no en el módulo de cómputo.

### Alcance del primer paso de laboratorio

Solo FM, una portadora, sin amplificador de potencia. SYNWAVE-MUX construye el compuesto FM (MPX) y los datos RDS; SYNWAVE-ENCODER solo prepara el audio y la señalización de servicios. Todo se ejecuta en un equipo anfitrión con señales sintéticas; nada se ha ejecutado en hardware SYNWAVE.

### Modelo del compuesto

`MpxEncoder` produce una muestra del compuesto por cada par de muestras izquierda/derecha: la suma mono, la señal de diferencia de 38 kHz, el piloto de 19 kHz (cerca del 9 %) y el RDS en 57 kHz (tres veces el piloto, por lo que va enganchado a él). Una muestra del compuesto de 1,0 representa la desviación de referencia (75 kHz como máximo). `rds.hpp` contiene la codificación de bloques RDS, el planificador de grupos y un decodificador que usan las pruebas. Todos los ajustes salen de un texto de configuración, véase `docs/examples/mux.conf`.

### Motor de señal FM

`synwave-signal-fm` convierte un fichero WAV en bloques de 5 ms del compuesto FM: un remuestreador asíncrono que sigue el reloj de la fuente, preénfasis, un límite de 15 kHz, el piloto y RDS. Los bloques cruzan un área de memoria compartida hasta una FPGA **simulada** con reloj virtual y terminan en un fichero marcado como simulado. El procesador multibanda de SYNWAVE-ENCODER puede intercalarse en el camino (`audio_processor`, apagado por defecto). No se emite nada; véase `docs/RUNNING.md`.

### Entrada EDI

`include/synwave/edi.hpp` es el modelo de un múltiplex DAB+ que llega como EDI desde un codificador o multiplexor externo, de modo que SYNWAVE pueda transmitir y vigilar un múltiplex cuyo audio se codificó en otro sitio. El lector es estricto: una trama que no sea exactamente lo que permiten los ajustes se rechaza con un motivo con nombre (`Error`), y nada se repara.

- Capa AF: la sincronía `AF`, la longitud de la carga, el número de secuencia, el byte de versión (indicador de CRC, mayor, menor) y el tipo de carga `T` (paquete TAG), seguidos de un CRC-16 (polinomio 0x1021, valor inicial 0xFFFF, resultado invertido) de todo lo anterior. La longitud debe coincidir exactamente con los bytes recibidos; un CRC ausente se rechaza mientras `require_crc` esté activo.
- Elementos TAG: un nombre de cuatro caracteres, una longitud en bits (un número entero de bytes) y el valor. El primero debe ser el elemento de protocolo `*ptr` (`DETI`), se admite como mucho un elemento `deti`, los elementos de subcanal `est<n>` (n de 1 a `max_sub_channels`) no pueden repetirse, el relleno `*dmy` se admite y cualquier otro nombre se rechaza salvo que `allow_unknown_tags` esté activo. Los límites del tamaño de la carga y del número de elementos impiden que una trama crezca sin freno.
- `StreamReader` comprueba además que los números de secuencia se suceden módulo 65536 (`strict_sequence`); un salto cuesta un rechazo.
- `include/synwave/edi_synth.hpp` genera tramas sintéticas (válidas a partir de pocos parámetros, y las piezas para romperlas de una forma elegida) y un generador aleatorio con semilla para las pruebas de tipo fuzz.
- Todos los límites salen de un texto de configuración, véase `docs/examples/edi.conf`.

El elemento DETI sigue ETSI TS 102 693 (figura 6): indicadores y contador de tramas (FCTH módulo 20, FCT módulo 250), STAT, MID, FP, MNSC y después la marca de tiempo opcional (8 bytes), el FIC (96 bytes, 128 en modo III, según diga MID) y RFUD (3 bytes). Los elementos opcionales `info`, `nasc` y `frpd` se aceptan y no se usan. Nada de esto ha visto una fuente EDI real ni se ha ejecutado en hardware SYNWAVE. No interviene ningún códec de audio: el audio llega ya codificado.

### Canal de información rápida (FIC)

`include/synwave/fic.hpp` genera el FIC de un múltiplex DAB en los modos de transmisión I a IV a partir de una lista de subcanales y servicios (ETSI EN 300 401): 30 bytes de FIG y un CRC en cada FIB, tres FIB cada 24 ms. `Carousel::next` entrega los 96 bytes del siguiente CIF: FIG 0/0 primero en uno de cada cuatro, FIG 0/1 y FIG 0/2 completos cada 96 ms, y las etiquetas (FIG 1/0 y FIG 1/1) en el hueco que queda, cada una al menos una vez por segundo. Solo audio en modo flujo con protección de error igual de los conjuntos A y B o, para el audio DAB, protección desigual (`include/synwave/uep.hpp`, tablas 8 y 15), e identificadores de servicio de 16 bits. También se señalizan componentes por paquetes con identificadores de servicio de 32 bits, enlaces entre servicios, información de frecuencias y etiquetas extendidas (FIG 2) (`docs/SIGNALLING.md`); los paquetes en sí no se generan aquí. La fecha y la hora, el país, el idioma, el tipo de programa, los anuncios y la señalización de diapositivas son opcionales (véase `docs/RUNNING.md`). Produce bytes en un equipo anfitrión.

### Múltiplex y salida ETI y EDI

`include/synwave/multiplex.hpp` une el FIC con el canal principal de servicio: cada 24 ms `Multiplexer::next` entrega una trama lógica con los 96 bytes de FIC y, para cada subcanal, los siguientes tasa binaria por 3 bytes de los datos que se le han metido (en DAB+, las supertramas del codificador). Un subcanal sin una trama completa envía ceros y cuenta un vaciado; su cola está limitada. `write_eti_ni` escribe la trama como ETI(NI) (ETSI ETS 300 799): palabra de sincronía, caracterización de trama, caracterización de flujos, CRC de cabecera, flujo principal y su CRC, rellenado hasta 6144 bytes, con marca de tiempo cuando la trama tiene hora. `read_eti_ni` comprueba todo ello y lo usan las pruebas.

`include/synwave/edi_out.hpp` escribe la misma trama como un paquete AF con un elemento DETI y un elemento `est<n>` por cada flujo (ETSI TS 102 693), que el lector de entrada EDI acepta. Se escriben los cuatro modos de transmisión; las marcas de tiempo no se han probado en una red de frecuencia única.

### Capa PFT y UDP

`include/synwave/pft.hpp` corta un paquete AF en fragmentos PFT (ETSI TS 102 821, apartado 7), con CRC de cabecera y direcciones de transporte opcionales, y los vuelve a unir en cualquier orden con memoria acotada. Con FEC el paquete se protege con Reed-Solomon RS(255,207) (`rs.hpp`, errores y borrados) y se entrelaza entre los fragmentos, de modo que pueden perderse hasta 5 fragmentos de cada paquete, o llegar mal algunos bytes. Un paquete solo se entrega si su longitud AF y su CRC son correctos.

`include/synwave/udp.hpp` envía los datagramas por UDP sobre IPv4. **El envío está apagado por defecto** (`udp_enabled`); los ajustes están en `docs/examples/edi_out.conf`. Solo se ha ejercitado en la dirección de bucle local: no se ha intercambiado nada con otro equipo EDI.

### Entradas y salidas de red

`synwave-muxd` toma un subcanal de un codificador que publica por **ZeroMQ**, como hace ODR-AudioEnc (DAB+ y DAB), o como EDI por TCP o UDP. El mismo EDI puede ir a **16 destinos más** (UDP con su propia protección PFT y Reed-Solomon, o TCP), cada uno con su interruptor. Con `watch_multiplex` un cambio de etiquetas e información de servicio se toma **sin parar**; un cambio de la organización se rechaza. El servicio de la cadena recibe estos ajustes y el múltiplex por el mismo fichero de aplicación, los prueba y vuelve atrás si no funcionan. Todo viene apagado; las entradas no tienen autenticación ni cifrado.

### Emisoras por streaming

`synwave_stations.py` hace un múltiplex DAB+ con emisoras de radio por internet, con ETI y EDI como salidas, codificado por ODR-AudioEnc o por una orden propia. Cada emisora elige su modo de canal (estéreo, mono o estéreo paramétrico en DAB+; estéreo, estéreo conjunto, mono dual o mono en DAB) o se alimenta de un codificador externo. El estéreo paramétrico solo se usa si se elige. Es software en un ordenador: no se transmite nada y no se ha probado ningún receptor. Véase `docs/STATIONS.md`.

## 🔧 Qué hay hoy

Una comprobación de la frecuencia prevista frente a las bandas objetivo de FM y DAB, el modelo de la señal compuesta FM y el generador RDS básico, el lector de entrada EDI, el generador del FIC DAB, un multiplexor con salida ETI y EDI, la capa PFT, el texto de configuración del múltiplex y un modelo de referencia de la codificación de canal y el OFDM, en C++, con pruebas en el ordenador. Un servicio conecta el multiplexor a las fuentes por fichero o por red, con marcas de tiempo e información de servicio opcional. El multiplexor señaliza componentes por paquetes, enlaces entre servicios e información de frecuencias; los paquetes en sí no los genera. No se ha intercambiado nada con otros equipos. El EDI puede ir además por dos caminos de red, unidos en la entrada, con estadísticas de pérdidas e inyección de fallos para las pruebas; probado solo en el ordenador y por la dirección de bucle local. También se simulan una red de frecuencia única y la pérdida de la referencia de tiempo, solo en el ordenador; no se emite nada. Los servicios DAB pueden usar además protección de error desigual o el conjunto B de la protección igual. Un reenviador (`synwave-ediforward`) vuelve a enviar por UDP y TCP un flujo EDI recibido, y un motor de señal FM escribe bloques de compuesto para una FPGA simulada. Toda salida de red está apagada por defecto. El servicio de la cadena puede además codificar audio real (de un fichero, un flujo web, una tarjeta de sonido, AES67 o RTP) con los codificadores de SYNWAVE-ENCODER, y tiene un instalador para Debian; ninguna fuente está activa si no se escribe. No se transmite nada.

Las emisoras por Internet se nivelan con un nivelador de volumen ligero propio (loudnorm de ffmpeg queda como opción), y la escritura de ETI y EDI a ficheros viene apagada de fábrica; las salidas en directo por TCP y UDP se mantienen.

## 📊 Estado del proyecto

| Elemento | Estado |
|---|---|
| Estructura, pruebas y CI | 🟡 |
| Funciones | 🟡 |
| Validación en hardware real | 🔴 |

🟡 empezado, 💡 previsto, 🔴 sin hacer.

## 📂 Estructura del repositorio

```text
SYNWAVE-MUX/
├── .github/
│       # Flujos de trabajo y plantillas
├── docs/
│       # Documentación y fuentes de las figuras
├── images/
│       # Banner, icono y figuras
├── include/
│       # Cabeceras públicas
├── tests/
│       # Pruebas
├── tools/
│       # Herramientas y validador del repositorio
├── README.md, README_deu.md, README_fra.md, README_ita.md
│   README_jpn.md, README_por.md, README_spa.md, README_zho.md
│       # Este documento en ocho idiomas
├── CODE_OF_CONDUCT.md, CONTRIBUTING.md, SECURITY.md
│   SUPPORT.md
│       # Contribución, conducta, seguridad y soporte
├── .gitattributes, .gitignore
│       # Ajustes de Git
├── CMakeLists.txt
│       # Configuración de compilación
├── build-test.bat, build-test.sh, build.bat, build.sh
│   test.bat, test.sh
│       # Lanzadores para compilar, probar y ejecutar
├── CHANGELOG.md
│       # Historial de cambios
├── LICENSE
│       # Texto de la licencia
└── synwave.project.json
        # Manifiesto del proyecto
```

<p align="center">
  <img src="images/repository-structure.svg" alt="Estructura del repositorio" width="100%">
</p>

## 🚀 Primeros pasos

Comprueba el repositorio y después compílalo y pruébalo. Las compilaciones se ejecutan además en GitHub Actions.

```bash
python tools/synwave_ci_validate.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

## 🛡️ Seguridad

Nada transmite por defecto. Armar es distinto de configurar, la inhibición de RF por hardware, independiente, tiene la última palabra y un dato caducado o ausente es desconocido, nunca correcto. Transmitir requiere licencia en la mayoría de países.

## 🔗 Repositorios relacionados

**SYNWAVE** está formado por repositorios independientes. Cada uno tiene su versión, sus pruebas y su README; esta es la familia completa:

* **[SYNWAVE-CORE](https://github.com/JuanenRac/SYNWAVE-CORE)** - El modelo común de SYNWAVE: los contratos y definiciones sobre los que se construyen los demás repositorios.
* **[SYNWAVE-DOCS](https://github.com/JuanenRac/SYNWAVE-DOCS)** - La documentación pública de SYNWAVE y las herramientas que dibujan la marca y escriben los README de todos los repositorios.
* **[SYNWAVE-SERVER](https://github.com/JuanenRac/SYNWAVE-SERVER)** - El servidor de SYNWAVE: el punto único con el que hablan los clientes para la API, el estado y la orquestación.
* **[SYNWAVE-STUDIO](https://github.com/JuanenRac/SYNWAVE-STUDIO)** - La aplicación web para configurar y operar SYNWAVE desde un ordenador.
* **[SYNWAVE-HMI](https://github.com/JuanenRac/SYNWAVE-HMI)** - La consola local del equipo, en una pantalla táctil ESP32-P4.
* **[SYNWAVE-ANDROID](https://github.com/JuanenRac/SYNWAVE-ANDROID)** - La aplicación Android para supervisar y controlar SYNWAVE desde un móvil o una tableta.
* **[SYNWAVE-IOS](https://github.com/JuanenRac/SYNWAVE-IOS)** - La aplicación para iPhone para supervisar y controlar SYNWAVE, adaptación de la de Android.
* **[SYNWAVE-WATCH-ANDROID](https://github.com/JuanenRac/SYNWAVE-WATCH-ANDROID)** - La aplicación Wear OS para alertas y un resumen breve del estado en la muñeca.
* **[SYNWAVE-MEDIA](https://github.com/JuanenRac/SYNWAVE-MEDIA)** - Ingesta de medios: fuentes, búferes, remuestreo y metadatos antes de codificar.
* **[SYNWAVE-ENCODER](https://github.com/JuanenRac/SYNWAVE-ENCODER)** - Los motores de codificación de SYNWAVE, desarrollados por el proyecto.
* **SYNWAVE-MUX** (este repositorio) - Multiplexación según cada estándar de difusión, para FM y DAB.
* **[SYNWAVE-BROADCAST](https://github.com/JuanenRac/SYNWAVE-BROADCAST)** - Planificación y coordinación de los servicios en emisión: perfiles, continuidad y conmutación por fallo.
* **[SYNWAVE-CONTROL](https://github.com/JuanenRac/SYNWAVE-CONTROL)** - La frontera entre los servicios y el hardware: abstracción, controladores y supervisión.
* **[SYNWAVE-FPGA](https://github.com/JuanenRac/SYNWAVE-FPGA)** - El diseño de la FPGA: la parte de tiempo real del camino de la señal y sus protecciones en hardware.
* **[SYNWAVE-RF](https://github.com/JuanenRac/SYNWAVE-RF)** - Control de RF: perfiles, permiso para transmitir, datos de calibración y telemetría.
* **[SYNWAVE-RF-ANALYZER](https://github.com/JuanenRac/SYNWAVE-RF-ANALYZER)** - Adquisición y medida sobre una muestra acoplada de la señal de salida.
* **[SYNWAVE-HARDWARE](https://github.com/JuanenRac/SYNWAVE-HARDWARE)** - Los ficheros de diseño de la placa portadora: conversores, relojes, RF de bajo nivel y enclavamiento.
* **[SYNWAVE-PA](https://github.com/JuanenRac/SYNWAVE-PA)** - El diseño de las etapas de potencia FM y DAB por separado, con sus filtros y refrigeración.
* **[SYNWAVE-POWER](https://github.com/JuanenRac/SYNWAVE-POWER)** - El diseño de las fuentes, la distribución en continua, las protecciones y el orden de encendido.
* **[SYNWAVE-FIRMWARE](https://github.com/JuanenRac/SYNWAVE-FIRMWARE)** - El firmware de los controladores de los módulos: etapas de potencia, fuentes y supervisor auxiliar.
* **[SYNWAVE-OS](https://github.com/JuanenRac/SYNWAVE-OS)** - La imagen Linux del módulo de cómputo, con sus servicios, actualización y recuperación.
* **[SYNWAVE-INFRA](https://github.com/JuanenRac/SYNWAVE-INFRA)** - Entrega: empaquetado, firma, listas de componentes, despliegue y vuelta atrás.
* **[SYNWAVE-TOOLS](https://github.com/JuanenRac/SYNWAVE-TOOLS)** - Herramientas de desarrollo: validadores, diagnóstico, análisis de registros y ayudas de laboratorio.
* **[SYNWAVE-TEST](https://github.com/JuanenRac/SYNWAVE-TEST)** - Simuladores, vectores de conformidad y bancos de prueba para todo el ecosistema.
* **[SYNWAVE-SDK](https://github.com/JuanenRac/SYNWAVE-SDK)** - Librerías cliente para programas que usan la API pública de SYNWAVE.
* **[SYNWAVE-UPDATER](https://github.com/JuanenRac/SYNWAVE-UPDATER)** - Busca, instala y actualiza los repositorios de SYNWAVE en un ordenador, un proyecto cada vez, desde la línea de comandos o una ventana en ocho idiomas.

## 👤 Autor

**JuanenRac (Electro Hobby 3D)** · electrohobby3d@gmail.com

## 📄 Licencia

Consulte [LICENSE](LICENSE) (GPL-3.0-or-later).
