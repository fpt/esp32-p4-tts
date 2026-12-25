# hello_tts

Speaks four texts through the speaker of a Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (ESP32-P4 rev v3.x, 32 MB of PSRAM and
flash): a greeting, one with numbers, one that arrives in fragments, and one that is interrupted by the next.

```sh
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.english" build     # or sdkconfig.japanese
uv run ../../tools/models.py flash --port PORT      # downloads the models, once
idf.py -p PORT flash monitor
```

`../../tools` is in the component this example came with. If you copy the example elsewhere, use the path of your
component there and in `main/idf_component.yml`. To change the language later, delete `sdkconfig` and `build` first, or use
`idf.py menuconfig`; then write the other models.

The log tells for each text how long the speech is, how long it took, when it started, and how much silence there was
between sentences because the next one was late:

```
hello_tts: 4050 ms of speech in 3188 ms, first audio after 290 ms, gaps 0 ms: Hi! This speech is made on the board, ...
```

For another board, replace `components/speaker`: `speaker_init()` and `speaker_write()` are all that `main/hello_tts.c`
uses.
