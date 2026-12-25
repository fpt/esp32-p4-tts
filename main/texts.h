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
#define LONG TEXTS[5]
