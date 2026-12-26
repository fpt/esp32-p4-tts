/* The texts for the languages of Kitten TTS, as phonemes, made with eSpeak NG: this example has no phonemizer, so that it stays free of
 * eSpeak's licence, the GPLv3. The component's README.md shows how to connect one. */
#pragma once

#include "sdkconfig.h"

#if CONFIG_P4_TTS_LANGUAGE_GERMAN
#define HELLO "hˈaloː! viː vɑːɾ dIn tˈɑːk?"    /* Hallo! Wie war dein Tag? */
#define NUMBERS "diː ʦˈuːkspɪʦə ɪst ʦvˈItWzˌɛndnɔønhˌʊndɜʦvˌIʊndzˌɛçʦɪç mˈeːtɜ hˈoːx. ziː ɪst dɛɾ hˈœkstə bˈɛɾk ɪn dˈɔøtʃlant."    /* Die Zugspitze ist zweitausendneunhundertzweiundsechzig Meter hoch. Sie ist der höchste Berg in Deutschland. */
#define LONG "fyːɾ diː zˈʊpə bɾˈWxst duː ʦvˈiːbəln, kˈɑrɔtən, kaɾtˈɔfəln ʊnt ˈɛtvɑːs bˈʊtɜ. ʃnˈIdə ʦuːˈeːɾst ˈaləs klˈIn ʊnt ɛɾhˈɪʦə diː bˈʊtɜ ɪn ˌInəm ɡɾˈoːsən tˈɔpf."    /* Für die Suppe brauchst du Zwiebeln, Karotten, Kartoffeln und etwas Butter. Schneide zuerst alles klein und erhitze die Butter in einem großen Topf. */
#define BYE "nɑːtˈyːɾlɪç, ɡˈɛɾn."    /* Natürlich, gern. */
static const char *const WRITTEN[] = { "am nˈaxmɪtˌɑːk k", "ˌan ɛs rˈɛɡnən, ˈ", "alzoː nˈɪm bˈɪtə ", "ˌInən ʃˈɪɾm mˈɪt." };    /* Am Nachmittag kann es regnen, also nimm bitte einen Schirm mit. */
#elif CONFIG_P4_TTS_LANGUAGE_SPANISH
#define HELLO "ˈola! kˈe tˈal ˈa ˈiðo tu ðˈia?"    /* ¡Hola! ¿Qué tal ha ido tu día? */
#define NUMBERS "el tˈAðe mˈiðe tɾˈes mˈil sˌeteθjˈɛntos kˈinθe mˈetɾos. ˈes la montˈaɲa mˈas ˈalta ðe espˈaɲa."    /* El Teide mide tres mil setecientos quince metros. Es la montaña más alta de España. */
#define LONG "pˌaɾa la sˈopa nˌeθesˈitas θeβˈoʎas, θˌanaˈoɾjas, patˈatas i ˈum pˈoko ðe mˌantekˈiʎa. pɾimˈeɾo kˈoɾtalo tˈoðo i kaljˈɛnta la mˌantekˈiʎa en ˈuna ˈoʎa ɣɾˈande."    /* Para la sopa necesitas cebollas, zanahorias, patatas y un poco de mantequilla. Primero córtalo todo y calienta la mantequilla en una olla grande. */
#define BYE "klˈaɾo, sim pɾoβlˈema."    /* Claro, sin problema. */
static const char *const WRITTEN[] = { "pwˈeðe ke ʎuˈeβ", "a poɾ la tˈaɾðe,", " asˈi ke ʎˈeβat", "e ˈum paɾˈaɣwas." };    /* Puede que llueva por la tarde, así que llévate un paraguas. */
#elif CONFIG_P4_TTS_LANGUAGE_FRENCH
#define HELLO "bɔ̃ʒˈuʁ ! kɔmˌɑ̃ sɛ pasˈe ta ʒuʁnˈe ?"    /* Bonjour ! Comment s'est passée ta journée ? */
#define NUMBERS "lə mˈɔ̃ blˈɑ̃ məzˈyʁ kˈatʁ mˈil yˈi sˈɑ̃ mˈɛtʁ. sɛ la ply ˈot mɔ̃tˈaɲ də fʁˈɑ̃s."    /* Le mont Blanc mesure quatre mille huit cents mètres. C'est la plus haute montagne de France. */
#define LONG "puʁ la sˈup, il tə fo dez onjˈɔ̃, de kaʁˈɔt, de pˈɔm də tˈɛʁ e œ̃ pø də bˈœʁ. kˈup dabˈɔʁ tut ɑ̃ mɔʁsˈoz e fˈɛ ʃofˈe lə bˈœʁ dɑ̃z yn ɡʁˈɑ̃d kasʁˈɔl."    /* Pour la soupe, il te faut des oignons, des carottes, des pommes de terre et un peu de beurre. Coupe d'abord tout en morceaux et fais chauffer le beurre dans une grande casserole. */
#define BYE "wˈi, bjˈɛ̃ sˈyːʁ."    /* Oui, bien sûr. */
static const char *const WRITTEN[] = { "il pløvʁˈa pˈøt", "ˈɛtʁ sɛt apʁˌɛmi", "dˈi, alˌɔʁ pʁˈɑ", "̃z œ̃ paʁaplyˈi." };    /* Il pleuvra peut-être cet après-midi, alors prends un parapluie. */
#else
#define HELLO "ʧˈao! komˈɛ andˈata la tˌʊa ʤornˈata?"    /* Ciao! Com'è andata la tua giornata? */
#define NUMBERS "il mˈonte bjˈanko e ˈalto kwatːromilaotːoʧˈɛnto mˈɛtrɪ. e la montˈaɲɲa pjʊ ˈalta ditˈalia."    /* Il Monte Bianco è alto quattromilaottocento metri. È la montagna più alta d'Italia. */
#define LONG "per la ʣˈupːa tɪ sˈɛrvono ʧipˈolle, karˈɔte, patˈate e ʊn pˈo dɪ bˈurɾo. prˈima tˈaʎa tˈutːo a pˈɛʦːɪ e skˈalda il bˈurɾo in ˌʊna pˈentola ɡrˈande."    /* Per la zuppa ti servono cipolle, carote, patate e un po' di burro. Prima taglia tutto a pezzi e scalda il burro in una pentola grande. */
#define BYE "ʧˈɛrto, neSˌʊn problˈɛma."    /* Certo, nessun problema. */
static const char *const WRITTEN[] = { "nel pomerˈiʤːo p", "otrˈɛbːe pjˈɔver", "e, kwˈindɪ prˈɛn", "dɪ ʊn ombrˈɛllo." };    /* Nel pomeriggio potrebbe piovere, quindi prendi un ombrello. */
#endif
