/* What bench and test speak: short texts show latency, long ones speed, and a greeting before a long sentence shows the
 * silence between them. */
#pragma once

#include "sdkconfig.h"

#if CONFIG_P4_TTS_LANGUAGE_JAPANESE

/* The first six as in tests/chibi_app/main/main.c */
static const char *const TEXTS[] = {
    "はい、わかりました。",
    "タイマーを五分にセットしました。",
    "午後から雨が降るかもしれないので、傘を持って出かけてください。",
    "富士山の高さは三千七百七十六メートルです。日本で一番高い山です。",
    "カレーを作るには、玉ねぎ、人参、じゃがいも、肉が必要です。まず、鍋に油を入れて中火で熱します。",
    "明日の会議は午前十時から始まりますので、五分前までに集まってください。資料は共有フォルダに入れておきました。",
    "こんばんは。今日はどんな一日でしたか？",
    "はい。明日は全国的に晴れますが北日本では風が強くなるでしょう。傘はいりません。",
    "そうですね。いいですよ。では、明日の朝七時に駅前の喫茶店で待ち合わせることにしましょう。",
};
#elif CONFIG_P4_TTS_KITTEN
/* Phonemes, as eSpeak NG gives them for the texts beside: this app has no phonemizer. The same six as above and a pair. */
#if CONFIG_P4_TTS_LANGUAGE_GERMAN
static const char *const TEXTS[] = {
    "nɑːtˈyːɾlɪç, ɡˈɛɾn.",    /* Natürlich, gern. */
    "dɛɾ tˈImə lˈɔøft jˌɛʦt fˈʏnf miːnˈuːtən.",    /* Der Timer läuft jetzt fünf Minuten. */
    "am nˈaxmɪtˌɑːk kˌan ɛs rˈɛɡnən, ˈalzoː nˈɪm bˈɪtə ˌInən ʃˈɪɾm mˈɪt.",    /* Am Nachmittag kann es regnen, also nimm bitte einen Schirm mit. */
    "diː ʦˈuːkspɪʦə ɪst ʦvˈItWzˌɛndnɔønhˌʊndɜʦvˌIʊndzˌɛçʦɪç mˈeːtɜ hˈoːx. ziː ɪst dɛɾ hˈœkstə bˈɛɾk ɪn dˈɔøtʃlant.",    /* Die Zugspitze ist zweitausendneunhundertzweiundsechzig Meter hoch. Sie ist der höchste Berg in Deutschland. */
    "fyːɾ diː zˈʊpə bɾˈWxst duː ʦvˈiːbəln, kˈɑrɔtən, kaɾtˈɔfəln ʊnt ˈɛtvɑːs bˈʊtɜ. ʃnˈIdə ʦuːˈeːɾst ˈaləs klˈIn ʊnt ɛɾhˈɪʦə diː bˈʊtɜ ɪn ˌInəm ɡɾˈoːsən tˈɔpf.",    /* Für die Suppe brauchst du Zwiebeln, Karotten, Kartoffeln und etwas Butter. Schneide zuerst alles klein und erhitze die Butter in einem großen Topf. */
    "hˈaloː! viː vɑːɾ dIn tˈɑːk?",    /* Hallo! Wie war dein Tag? */
    "hˈaloː! viː vɑːɾ dIn tˈɑːk? am nˈaxmɪtˌɑːk kˌan ɛs rˈɛɡnən, ˈalzoː nˈɪm bˈɪtə ˌInən ʃˈɪɾm mˈɪt.",    /* Hallo! Wie war dein Tag? Am Nachmittag kann es regnen, also nimm bitte einen Schirm mit. */
};
#elif CONFIG_P4_TTS_LANGUAGE_SPANISH
static const char *const TEXTS[] = {
    "klˈaɾo, sim pɾoβlˈema.",    /* Claro, sin problema. */
    "el tˌempoɾˌiθaðˈoɾ estˈa pwˈesto a θˈinko minˈutos.",    /* El temporizador está puesto a cinco minutos. */
    "pwˈeðe ke ʎuˈeβa poɾ la tˈaɾðe, asˈi ke ʎˈeβate ˈum paɾˈaɣwas.",    /* Puede que llueva por la tarde, así que llévate un paraguas. */
    "el tˈAðe mˈiðe tɾˈes mˈil sˌeteθjˈɛntos kˈinθe mˈetɾos. ˈes la montˈaɲa mˈas ˈalta ðe espˈaɲa.",    /* El Teide mide tres mil setecientos quince metros. Es la montaña más alta de España. */
    "pˌaɾa la sˈopa nˌeθesˈitas θeβˈoʎas, θˌanaˈoɾjas, patˈatas i ˈum pˈoko ðe mˌantekˈiʎa. pɾimˈeɾo kˈoɾtalo tˈoðo i kaljˈɛnta la mˌantekˈiʎa en ˈuna ˈoʎa ɣɾˈande.",    /* Para la sopa necesitas cebollas, zanahorias, patatas y un poco de mantequilla. Primero córtalo todo y calienta la mantequilla en una olla grande. */
    "ˈola! kˈe tˈal ˈa ˈiðo tu ðˈia?",    /* ¡Hola! ¿Qué tal ha ido tu día? */
    "ˈola! kˈe tˈal ˈa ˈiðo tu ðˈia? pwˈeðe ke ʎuˈeβa poɾ la tˈaɾðe, asˈi ke ʎˈeβate ˈum paɾˈaɣwas.",    /* ¡Hola! ¿Qué tal ha ido tu día? Puede que llueva por la tarde, así que llévate un paraguas. */
};
#elif CONFIG_P4_TTS_LANGUAGE_FRENCH
static const char *const TEXTS[] = {
    "wˈi, bjˈɛ̃ sˈyːʁ.",    /* Oui, bien sûr. */
    "lə minytˈœʁ ɛ ʁeɡlˈe syʁ sˈɛ̃k minˈyt.",    /* Le minuteur est réglé sur cinq minutes. */
    "il pløvʁˈa pˈøtˈɛtʁ sɛt apʁˌɛmidˈi, alˌɔʁ pʁˈɑ̃z œ̃ paʁaplyˈi.",    /* Il pleuvra peut-être cet après-midi, alors prends un parapluie. */
    "lə mˈɔ̃ blˈɑ̃ məzˈyʁ kˈatʁ mˈil yˈi sˈɑ̃ mˈɛtʁ. sɛ la ply ˈot mɔ̃tˈaɲ də fʁˈɑ̃s.",    /* Le mont Blanc mesure quatre mille huit cents mètres. C'est la plus haute montagne de France. */
    "puʁ la sˈup, il tə fo dez onjˈɔ̃, de kaʁˈɔt, de pˈɔm də tˈɛʁ e œ̃ pø də bˈœʁ. kˈup dabˈɔʁ tut ɑ̃ mɔʁsˈoz e fˈɛ ʃofˈe lə bˈœʁ dɑ̃z yn ɡʁˈɑ̃d kasʁˈɔl.",    /* Pour la soupe, il te faut des oignons, des carottes, des pommes de terre et un peu de beurre. Coupe d'abord tout en morceaux et fais chauffer le beurre dans une grande casserole. */
    "bɔ̃ʒˈuʁ ! kɔmˌɑ̃ sɛ pasˈe ta ʒuʁnˈe ?",    /* Bonjour ! Comment s'est passée ta journée ? */
    "bɔ̃ʒˈuʁ ! kɔmˌɑ̃ sɛ pasˈe ta ʒuʁnˈe ? il pløvʁˈa pˈøtˈɛtʁ sɛt apʁˌɛmidˈi, alˌɔʁ pʁˈɑ̃z œ̃ paʁaplyˈi.",    /* Bonjour ! Comment s'est passée ta journée ? Il pleuvra peut-être cet après-midi, alors prends un parapluie. */
};
#else
static const char *const TEXTS[] = {
    "ʧˈɛrto, neSˌʊn problˈɛma.",    /* Certo, nessun problema. */
    "il tˈImer e impostˈato sʊ ʧˈinkwe minˈutɪ.",    /* Il timer è impostato su cinque minuti. */
    "nel pomerˈiʤːo potrˈɛbːe pjˈɔvere, kwˈindɪ prˈɛndɪ ʊn ombrˈɛllo.",    /* Nel pomeriggio potrebbe piovere, quindi prendi un ombrello. */
    "il mˈonte bjˈanko e ˈalto kwatːromilaotːoʧˈɛnto mˈɛtrɪ. e la montˈaɲɲa pjʊ ˈalta ditˈalia.",    /* Il Monte Bianco è alto quattromilaottocento metri. È la montagna più alta d'Italia. */
    "per la ʣˈupːa tɪ sˈɛrvono ʧipˈolle, karˈɔte, patˈate e ʊn pˈo dɪ bˈurɾo. prˈima tˈaʎa tˈutːo a pˈɛʦːɪ e skˈalda il bˈurɾo in ˌʊna pˈentola ɡrˈande.",    /* Per la zuppa ti servono cipolle, carote, patate e un po' di burro. Prima taglia tutto a pezzi e scalda il burro in una pentola grande. */
    "ʧˈao! komˈɛ andˈata la tˌʊa ʤornˈata?",    /* Ciao! Com'è andata la tua giornata? */
    "ʧˈao! komˈɛ andˈata la tˌʊa ʤornˈata? nel pomerˈiʤːo potrˈɛbːe pjˈɔvere, kwˈindɪ prˈɛndɪ ʊn ombrˈɛllo.",    /* Ciao! Com'è andata la tua giornata? Nel pomeriggio potrebbe piovere, quindi prendi un ombrello. */
};
#endif
#define LONG TEXTS[4]
#else
/* Leokani's own samples cover greetings, numbers, units and names. */
static const char *const TEXTS[] = {
    "Sure, no problem.",
    "Hello! I'm a small text-to-speech model, and I run on an ordinary computer.",
    "That sounds like a great plan! Let me know how it goes, and good luck tomorrow.",
    "Your flight leaves on March 14th at 7:45 AM, and the fare is 219 dollars.",
    "Maria Gonzalez and Hiroshi Tanaka are meeting Dr. Okafor in Minneapolis on Friday.",
    "The old lighthouse stood at the edge of the bay for more than a century, and every evening the keeper "
    "climbed one hundred and twelve steps to light the lamp.",
    "Hi! The old lighthouse stood at the edge of the bay for more than a century.",
};
#endif
#define TEXT_COUNT (int)(sizeof TEXTS / sizeof TEXTS[0])
#define SHORT TEXTS[0]
#ifndef LONG
#define LONG TEXTS[5]
#endif
