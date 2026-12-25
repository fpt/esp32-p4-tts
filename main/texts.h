/* What bench and test speak: short texts show latency, long ones speed. */
#pragma once

/* Leokani's own samples cover greetings, numbers, units and names. */
static const char *const ENGLISH[] = {
    "Sure, no problem.",
    "Hello! I'm a small text-to-speech model, and I run on an ordinary computer.",
    "That sounds like a great plan! Let me know how it goes, and good luck tomorrow.",
    "Your flight leaves on March 14th at 7:45 AM, and the fare is 219 dollars.",
    "Maria Gonzalez and Hiroshi Tanaka are meeting Dr. Okafor in Minneapolis on Friday.",
    "The old lighthouse stood at the edge of the bay for more than a century, and every evening the keeper "
    "climbed one hundred and twelve steps to light the lamp.",
};

/* The same as in japanese/main/main.c */
static const char *const JAPANESE[] = {
    "はい、わかりました。",
    "タイマーを五分にセットしました。",
    "午後から雨が降るかもしれないので、傘を持って出かけてください。",
    "富士山の高さは三千七百七十六メートルです。日本で一番高い山です。",
    "カレーを作るには、玉ねぎ、人参、じゃがいも、肉が必要です。まず、鍋に油を入れて中火で熱します。",
    "明日の会議は午前十時から始まりますので、五分前までに集まってください。資料は共有フォルダに入れておきました。",
};

static const char *const MIXED[] = {
    "Good morning! おはようございます。",
    "こんばんは。今日はどんな一日でしたか？",
    "The word for cat is very short. 猫です。 The word for dog is just as short. 犬です。",
    "Wi-Fiに接続しました。 You are now connected to the network. 音楽を再生しますか？",
};
