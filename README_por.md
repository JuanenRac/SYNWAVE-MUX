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
  <a href="README_spa.md">Español</a> |
  <a href="README_deu.md">Deutsch</a> |
  <a href="README_fra.md">Français</a> |
  <a href="README_ita.md">Italiano</a> |
  <a href="README_jpn.md">日本語</a> |
  <a href="README_zho.md">简体中文</a> |
  <b>Português</b>
</p>

**Multiplexagem conforme a norma de difusão, para FM e DAB.**

<p align="center">
  <img src="https://img.shields.io/badge/License-GPL%203.0--or--later-D90429.svg" alt="GPL-3.0-or-later">
  <img src="https://img.shields.io/badge/Language-C%2B%2B20-5E656E.svg" alt="Language: C++20">
  <img src="https://img.shields.io/badge/Version-0.1.2-D90429.svg" alt="Version: 0.1.2">
  <img src="https://img.shields.io/badge/Maturity-scaffolding-0B0B0D.svg" alt="Maturity: scaffolding">
</p>

---

**Estado real:** Este repositório está numa fase inicial. Só está implementado o indicado abaixo e nada foi executado em hardware real SYNWAVE.

---

## 📋 Resumo

| | |
|---|---|
| Versão | `0.1.2` |
| Maturidade | Fase inicial |
| Tecnologia | C++20 |
| Destino | Linux no módulo de computação |
| Licença | GPL-3.0-or-later |
| Testes | 38 (`ctest`) |

## 📡 O que é

Multiplexagem conforme a norma de difusão, para FM e DAB.

O SYNWAVE é um projeto de emissor e excitador digital FM (87-108 MHz) e DAB (174-230 MHz) com saída RF de baixo nível para amplificadores externos. São objetivos de desenho, não valores medidos.

## 🧩 Arquitetura

<p align="center">
  <img src="images/architecture.svg" alt="Arquitetura" width="100%">
</p>

Recebe as tramas do SYNWAVE-ENCODER. O SYNWAVE-MUX gera o composto FM e os dados RDS; o OFDM do DAB será gerado na FPGA, não no módulo de computação.

### Âmbito do primeiro passo de laboratório

Apenas FM, uma portadora, sem amplificador de potência. O SYNWAVE-MUX constrói o composto FM (MPX) e os dados RDS; o SYNWAVE-ENCODER apenas prepara o áudio e a sinalização de serviços. Tudo corre num computador anfitrião com sinais sintéticos; ainda nada correu em hardware SYNWAVE.

### Modelo do composto

O `MpxEncoder` produz uma amostra do composto por cada par de amostras esquerda/direita: a soma mono, o sinal de diferença de 38 kHz, o piloto de 19 kHz (cerca de 9 %) e o RDS a 57 kHz (três vezes o piloto, pelo que fica preso a ele). Uma amostra do composto de 1,0 corresponde ao desvio de referência (75 kHz no máximo). O `rds.hpp` contém a codificação dos blocos RDS, o planeador de grupos e um descodificador usado pelos testes. Todas as definições vêm de um texto de configuração, veja `docs/examples/mux.conf`.

### Motor de sinal FM

O `synwave-signal-fm` transforma um ficheiro WAV em blocos de 5 ms do composto FM: um reamostrador assíncrono que acompanha o relógio da fonte, pré-ênfase, um limite de 15 kHz, o piloto e RDS. Os blocos atravessam uma área de memória partilhada até uma FPGA **simulada** com relógio virtual e terminam num ficheiro marcado como simulado. O processador multibanda do SYNWAVE-ENCODER pode ser intercalado no caminho (`audio_processor`, desligado por predefinição). Nada é transmitido; ver `docs/RUNNING.md`.

### Entrada EDI

`include/synwave/edi.hpp` é o modelo de um multiplex DAB+ que chega como EDI de um codificador ou multiplexador externo, para que o SYNWAVE possa transmitir e monitorizar um multiplex cujo áudio foi codificado noutro sítio. O leitor é estrito: uma trama que não seja exatamente o que as definições permitem é rejeitada com um motivo nomeado (`Error`), e nada é reparado.

- Camada AF: a sincronização `AF`, o comprimento da carga, o número de sequência, o byte de versão (indicador de CRC, maior, menor) e o tipo de carga `T` (pacote TAG), seguidos de um CRC-16 (polinómio 0x1021, valor inicial 0xFFFF, resultado invertido) sobre tudo o que antecede. O comprimento tem de coincidir exatamente com os bytes recebidos; um CRC em falta é rejeitado enquanto `require_crc` estiver ativo.
- Itens TAG: um nome de quatro caracteres, um comprimento em bits (um número inteiro de bytes) e o valor. O primeiro tem de ser o item de protocolo `*ptr` (`DETI`), admite-se no máximo um item `deti`, os itens de subcanal `est<n>` (n de 1 a `max_sub_channels`) não podem repetir-se, o preenchimento `*dmy` é admitido e qualquer outro nome é rejeitado a menos que `allow_unknown_tags` esteja ativo. Limites no tamanho da carga e no número de itens impedem que uma trama cresça sem freio.
- O `StreamReader` verifica ainda que os números de sequência se sucedem módulo 65536 (`strict_sequence`); uma falha custa uma rejeição.
- `include/synwave/edi_synth.hpp` gera tramas sintéticas (válidas a partir de poucos parâmetros, e as peças para as estragar de uma forma escolhida) e um gerador aleatório com semente para os testes do tipo fuzz.
- Todos os limites vêm de um texto de configuração, veja `docs/examples/edi.conf`.

O item DETI segue a ETSI TS 102 693 (figura 6): indicadores e contagem de tramas (FCTH módulo 20, FCT módulo 250), STAT, MID, FP, MNSC e depois a marca temporal opcional (8 bytes), o FIC (96 bytes, 128 no modo III, conforme o MID) e o RFUD (3 bytes). Os itens opcionais `info`, `nasc` e `frpd` são aceites e não usados. Nada disto viu uma fonte EDI real nem correu em hardware SYNWAVE. Não intervém nenhum codec de áudio: o áudio chega já codificado.

### Canal de informação rápida (FIC)

O `include/synwave/fic.hpp` gera o FIC de um multiplex DAB nos modos de transmissão I a IV a partir de uma lista de subcanais e serviços (ETSI EN 300 401): 30 bytes de FIG e um CRC em cada FIB, três FIB a cada 24 ms. O `Carousel::next` dá os 96 bytes do CIF seguinte: a FIG 0/0 em primeiro num de cada quatro, as FIG 0/1 e 0/2 completas a cada 96 ms e as etiquetas (FIG 1/0 e FIG 1/1) no espaço que sobra, cada uma pelo menos uma vez por segundo. Apenas áudio em modo de fluxo com proteção de erros igual dos conjuntos A e B ou, para o áudio DAB, proteção desigual (`include/synwave/uep.hpp`, tabelas 8 e 15), e identificadores de serviço de 16 bits. São também sinalizados componentes em pacotes com identificadores de serviço de 32 bits, ligação entre serviços, informação de frequências e etiquetas alargadas (FIG 2) (`docs/SIGNALLING.md`); os pacotes em si não são produzidos aqui. A data e a hora, o país, o idioma, o tipo de programa, os anúncios e a sinalização de diapositivos são opcionais (ver `docs/RUNNING.md`). Produz bytes num computador anfitrião.

### Multiplex e saída ETI e EDI

O `include/synwave/multiplex.hpp` junta o FIC ao canal de serviço principal: a cada 24 ms o `Multiplexer::next` dá uma trama lógica com os 96 bytes de FIC e, para cada subcanal, os débito binário vezes 3 bytes seguintes dos dados nele inseridos (no DAB+, as supertramas do codificador). Um subcanal sem uma trama completa envia zeros e conta um esvaziamento; a sua fila é limitada. O `write_eti_ni` escreve a trama como ETI(NI) (ETSI ETS 300 799): palavra de sincronismo, caracterização da trama, caracterização dos fluxos, CRC do cabeçalho, fluxo principal e o seu CRC, preenchida até 6144 bytes, com marca temporal quando a trama tem hora. O `read_eti_ni` verifica tudo isto e é usado pelos testes.

O `include/synwave/edi_out.hpp` escreve a mesma trama como um pacote AF com um item DETI e um item `est<n>` por cada fluxo (ETSI TS 102 693), que o leitor de entrada EDI aceita. São escritos os quatro modos de transmissão; as marcas temporais não foram experimentadas numa rede de frequência única.

### Camada PFT e UDP

O `include/synwave/pft.hpp` corta um pacote AF em fragmentos PFT (ETSI TS 102 821, secção 7), com CRC de cabeçalho e endereços de transporte opcionais, e volta a juntá-los por qualquer ordem com memória limitada. Com FEC, o pacote é protegido com Reed-Solomon RS(255,207) (`rs.hpp`, erros e apagamentos) e entrelaçado pelos fragmentos, pelo que se podem perder até 5 fragmentos de cada pacote, ou alguns bytes podem vir errados. Um pacote só é entregue se o comprimento AF e o CRC estiverem certos.

O `include/synwave/udp.hpp` envia os datagramas por UDP sobre IPv4. **O envio vem desligado** (`udp_enabled`); as definições estão em `docs/examples/edi_out.conf`. Só foi exercitado no endereço de loopback: nada foi trocado com outro equipamento EDI.

### Entradas e saídas de rede

O `synwave-muxd` recebe um subcanal de um codificador que publica por **ZeroMQ**, como o ODR-AudioEnc (DAB+ e DAB), ou como EDI por TCP ou UDP. O mesmo EDI pode seguir para **mais 16 destinos** (UDP com a sua própria proteção PFT e Reed-Solomon, ou TCP), cada um com o seu interruptor. Com `watch_multiplex`, uma alteração de etiquetas e informação de serviço é aceite **sem parar**; uma alteração da organização é recusada. O serviço da cadeia recebe estas definições e o multiplex pelo mesmo ficheiro de aplicação, experimenta-as e volta atrás se não funcionarem. Tudo vem desligado; as entradas não têm autenticação nem cifra.

### Estações por streaming

O `synwave_stations.py` faz um multiplex DAB+ a partir de rádios em streaming, com ETI e EDI como saídas, codificado pelo ODR-AudioEnc ou por um comando próprio. Cada estação escolhe o seu modo de canal (estéreo, mono ou estéreo paramétrico em DAB+; estéreo, estéreo conjunto, mono duplo ou mono em DAB) ou é alimentada por um codificador externo. O estéreo paramétrico só é usado quando escolhido. É software num computador: nada é transmitido e nenhum recetor foi experimentado. Ver `docs/STATIONS.md`.

## 🔧 O que existe hoje

Uma verificação da frequência prevista face às bandas FM e DAB, o modelo do sinal composto FM e o gerador RDS básico, o leitor da entrada EDI, o gerador do FIC DAB, um multiplexador com saídas ETI e EDI, a camada PFT, o texto de configuração do multiplex e um modelo de referência da codificação de canal e do OFDM, em C++, com testes no computador. Um serviço liga o multiplexador às fontes por ficheiro ou rede, com marcas temporais e informação de serviço opcional. O multiplexador sinaliza componentes em pacotes, ligação entre serviços e informação de frequências; não produz os pacotes em si. Nada foi trocado com outros equipamentos. O EDI pode ainda seguir por dois caminhos de rede, reunidos na entrada, com estatísticas de perdas e injeção de falhas para os testes; experimentado apenas no computador e no endereço de loopback. São também simuladas uma rede de frequência única e a perda da referência de tempo, apenas no computador; nada é emitido. Os serviços DAB podem também usar proteção de erros desigual ou o conjunto B da proteção igual. Um reencaminhador (`synwave-ediforward`) volta a enviar por UDP e TCP um fluxo EDI recebido, e um motor de sinal FM escreve blocos de composto para uma FPGA simulada. Todas as saídas de rede estão desligadas por omissão. O serviço da cadeia pode também codificar áudio real (de um ficheiro, um fluxo web, uma placa de som, AES67 ou RTP) com os codificadores do SYNWAVE-ENCODER, e tem um instalador para Debian; nenhuma fonte fica ativa se não for escrita. Nada é transmitido.

As estações em streaming são niveladas por um nivelador de volume leve do próprio projeto (o loudnorm do ffmpeg fica como opção), e a escrita de ETI e EDI em ficheiros vem desligada de origem; as saídas em direto por TCP e UDP mantêm-se.

## 📊 Estado do projeto

| Item | Estado |
|---|---|
| Estrutura, testes e CI | 🟡 |
| Funcionalidades | 🟡 |
| Validação em hardware real | 🔴 |

🟡 iniciado, 💡 previsto, 🔴 por fazer.

## 📂 Estrutura do repositório

```text
SYNWAVE-MUX/
├── .github/
│       # Fluxos de trabalho e modelos
├── docs/
│       # Documentação e fontes das figuras
├── images/
│       # Banner, ícone e figuras
├── include/
│       # Cabeçalhos públicos
├── tests/
│       # Testes
├── tools/
│       # Ferramentas e validador
├── README.md, README_deu.md, README_fra.md, README_ita.md
│   README_jpn.md, README_por.md, README_spa.md, README_zho.md
│       # Este documento em oito idiomas
├── CODE_OF_CONDUCT.md, CONTRIBUTING.md, SECURITY.md
│   SUPPORT.md
│       # Contribuição, conduta, segurança e apoio
├── .gitattributes, .gitignore
│       # Definições do Git
├── CMakeLists.txt
│       # Configuração de compilação
├── build-test.bat, build-test.sh, build.bat, build.sh
│   test.bat, test.sh
│       # Lançadores para compilar, testar e executar
├── CHANGELOG.md
│       # Histórico de alterações
├── LICENSE
│       # Texto da licença
└── synwave.project.json
        # Manifesto do projeto
```

<p align="center">
  <img src="images/repository-structure.svg" alt="Estrutura do repositório" width="100%">
</p>

## 🚀 Primeiros passos

Verifique o repositório e depois compile e teste. As compilações também correm no GitHub Actions.

```bash
python tools/synwave_ci_validate.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

## 🛡️ Segurança

Nada emite por omissão. Armar é distinto de configurar, a inibição de RF por hardware, independente, tem a última palavra, e um valor desatualizado ou em falta é desconhecido, nunca bom. Emitir exige licença na maioria dos países.

## 🔗 Repositórios relacionados

**SYNWAVE** é composto por repositórios independentes. Cada um tem a sua versão, os seus testes e o seu README; esta é a família completa:

* **[SYNWAVE-CORE](https://github.com/JuanenRac/SYNWAVE-CORE)** - O modelo comum do SYNWAVE: os contratos e definições em que os outros repositórios assentam.
* **[SYNWAVE-DOCS](https://github.com/JuanenRac/SYNWAVE-DOCS)** - A documentação pública do SYNWAVE e as ferramentas que desenham a marca e escrevem os README de todos os repositórios.
* **[SYNWAVE-SERVER](https://github.com/JuanenRac/SYNWAVE-SERVER)** - O servidor do SYNWAVE: o ponto único com que os clientes falam para a API, o estado e a orquestração.
* **[SYNWAVE-STUDIO](https://github.com/JuanenRac/SYNWAVE-STUDIO)** - A aplicação web para configurar e operar o SYNWAVE a partir de um computador.
* **[SYNWAVE-HMI](https://github.com/JuanenRac/SYNWAVE-HMI)** - A consola local do equipamento, num ecrã tátil ESP32-P4.
* **[SYNWAVE-ANDROID](https://github.com/JuanenRac/SYNWAVE-ANDROID)** - A aplicação Android para supervisionar e controlar o SYNWAVE a partir de um telemóvel ou tablet.
* **[SYNWAVE-IOS](https://github.com/JuanenRac/SYNWAVE-IOS)** - A aplicação para iPhone para supervisionar e controlar o SYNWAVE, uma adaptação da versão Android.
* **[SYNWAVE-WATCH-ANDROID](https://github.com/JuanenRac/SYNWAVE-WATCH-ANDROID)** - A aplicação Wear OS para alertas e um resumo breve do estado no pulso.
* **[SYNWAVE-MEDIA](https://github.com/JuanenRac/SYNWAVE-MEDIA)** - Ingestão de média: fontes, buffers, reamostragem e metadados antes da codificação.
* **[SYNWAVE-ENCODER](https://github.com/JuanenRac/SYNWAVE-ENCODER)** - Os motores de codificação do SYNWAVE, desenvolvidos pelo projeto.
* **SYNWAVE-MUX** (este repositório) - Multiplexagem conforme a norma de difusão, para FM e DAB.
* **[SYNWAVE-BROADCAST](https://github.com/JuanenRac/SYNWAVE-BROADCAST)** - Planeamento e coordenação dos serviços no ar: perfis, continuidade e comutação em falha.
* **[SYNWAVE-CONTROL](https://github.com/JuanenRac/SYNWAVE-CONTROL)** - A fronteira entre os serviços e o hardware: abstração, controladores e supervisão.
* **[SYNWAVE-FPGA](https://github.com/JuanenRac/SYNWAVE-FPGA)** - O desenho da FPGA: a parte de tempo real do caminho do sinal e as suas proteções em hardware.
* **[SYNWAVE-RF](https://github.com/JuanenRac/SYNWAVE-RF)** - Controlo de RF: perfis, permissão para emitir, dados de calibração e telemetria.
* **[SYNWAVE-RF-ANALYZER](https://github.com/JuanenRac/SYNWAVE-RF-ANALYZER)** - Aquisição e medição sobre uma amostra acoplada do sinal de saída.
* **[SYNWAVE-HARDWARE](https://github.com/JuanenRac/SYNWAVE-HARDWARE)** - Os ficheiros de desenho da placa de suporte: conversores, relógios, RF de baixo nível e encravamento.
* **[SYNWAVE-PA](https://github.com/JuanenRac/SYNWAVE-PA)** - O desenho de andares de potência FM e DAB separados, com filtros e arrefecimento.
* **[SYNWAVE-POWER](https://github.com/JuanenRac/SYNWAVE-POWER)** - O desenho das fontes, da distribuição em corrente contínua, das proteções e da ordem de arranque.
* **[SYNWAVE-FIRMWARE](https://github.com/JuanenRac/SYNWAVE-FIRMWARE)** - O firmware dos controladores dos módulos: andares de potência, fontes e supervisor auxiliar.
* **[SYNWAVE-OS](https://github.com/JuanenRac/SYNWAVE-OS)** - A imagem Linux do módulo de computação, com serviços, atualização e recuperação.
* **[SYNWAVE-INFRA](https://github.com/JuanenRac/SYNWAVE-INFRA)** - Entrega: empacotamento, assinatura, listas de componentes, instalação e reversão.
* **[SYNWAVE-TOOLS](https://github.com/JuanenRac/SYNWAVE-TOOLS)** - Ferramentas de desenvolvimento: validadores, diagnóstico, análise de registos e apoios de laboratório.
* **[SYNWAVE-TEST](https://github.com/JuanenRac/SYNWAVE-TEST)** - Simuladores, vetores de conformidade e bancadas de ensaio para todo o ecossistema.
* **[SYNWAVE-SDK](https://github.com/JuanenRac/SYNWAVE-SDK)** - Bibliotecas cliente para programas que usam a API pública do SYNWAVE.
* **[SYNWAVE-UPDATER](https://github.com/JuanenRac/SYNWAVE-UPDATER)** - Encontra, instala e atualiza os repositórios SYNWAVE num computador, um projeto de cada vez, na linha de comandos ou numa janela em oito idiomas.

## 👤 Autor

**JuanenRac (Electro Hobby 3D)** · electrohobby3d@gmail.com

## 📄 Licença

Consulte [LICENSE](LICENSE) (GPL-3.0-or-later).
