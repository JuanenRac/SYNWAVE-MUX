# =============================================================================
# SYNWAVE - tools/station_languages.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The languages a DAB service can announce: the codes of ETSI TS 101 756, each with its English name and, where there is
one, its language tag (BCP 47), so that a client can show the name in the language of its interface. These are the
languages of what is broadcast, not those of any interface."""
from __future__ import annotations

# code (hexadecimal) | tag | name
_TABLE = """
00||Not stated
01|sq|Albanian
02|br|Breton
03|ca|Catalan
04|hr|Croatian
05|cy|Welsh
06|cs|Czech
07|da|Danish
08|de|German
09|en|English
0A|es|Spanish
0B|eo|Esperanto
0C|et|Estonian
0D|eu|Basque
0E|fo|Faroese
0F|fr|French
10|fy|Frisian
11|ga|Irish
12|gd|Gaelic
13|gl|Galician
14|is|Icelandic
15|it|Italian
16|se|Sami
17|la|Latin
18|lv|Latvian
19|lb|Luxembourgish
1A|lt|Lithuanian
1B|hu|Hungarian
1C|mt|Maltese
1D|nl|Dutch
1E|no|Norwegian
1F|oc|Occitan
20|pl|Polish
21|pt|Portuguese
22|ro|Romanian
23|rm|Romansh
24|sr|Serbian
25|sk|Slovak
26|sl|Slovene
27|fi|Finnish
28|sv|Swedish
29|tr|Turkish
2A|nl-BE|Flemish
2B|wa|Walloon
40||Background sound
45|zu|Zulu
46|vi|Vietnamese
47|uz|Uzbek
48|ur|Urdu
49|uk|Ukrainian
4A|th|Thai
4B|te|Telugu
4C|tt|Tatar
4D|ta|Tamil
4E|tg|Tajik
4F|sw|Swahili
50|srn|Sranan Tongo
51|so|Somali
52|si|Sinhala
53|sn|Shona
54|sh|Serbo-Croatian
55|rue|Rusyn
56|ru|Russian
57|qu|Quechua
58|ps|Pashto
59|pa|Punjabi
5A|fa|Persian
5B|pap|Papiamento
5C|or|Odia
5D|ne|Nepali
5E|nd|Ndebele
5F|mr|Marathi
60|ro-MD|Moldavian
61|ms|Malay
62|mg|Malagasy
63|mk|Macedonian
64|lo|Lao
65|ko|Korean
66|km|Khmer
67|kk|Kazakh
68|kn|Kannada
69|ja|Japanese
6A|id|Indonesian
6B|hi|Hindi
6C|he|Hebrew
6D|ha|Hausa
6E|gn|Guarani
6F|gu|Gujarati
70|el|Greek
71|ka|Georgian
72|ff|Fula
73|prs|Dari
74|cv|Chuvash
75|zh|Chinese
76|my|Burmese
77|bg|Bulgarian
78|bn|Bengali
79|be|Belarusian
7A|bm|Bambara
7B|az|Azerbaijani
7C|as|Assamese
7D|hy|Armenian
7E|ar|Arabic
7F|am|Amharic
"""

LANGUAGES = tuple({"code": int(code, 16), "tag": tag, "name": name}
                  for code, tag, name in (line.split("|", 2) for line in _TABLE.strip().splitlines()))
