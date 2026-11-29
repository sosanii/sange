# Interface languages

Sange supports English and Russian on desktop (Linux, Windows and macOS) and
Android. Select **Interface language** in Settings. Changes apply immediately,
including native desktop menus, and are saved under `interface/language` in
QSettings. On first launch, Russian is selected for a Russian system locale;
other system locales use English.

QML interface strings use `qsTr()`. The English source-to-translation catalog is
`src/translations_en.inc`; `src/languagecontroller.h` supplies it through Qt's
translator API. Russian is the source language. Add both the `qsTr()` call and
its English catalog entry when adding interface text. Native menu strings use
`QCoreApplication::translate()`. This does not require Linguist tools or extra
runtime dependencies. Track metadata, user content, plugin-provided content,
and service-provided error details retain their original language.

Application-owned backend errors and statuses use `sangeTr()` from
`src/backendmessages.h` and the same English catalog. Translate the application
message before appending user, system, plugin or service details; never pass
external content to the translator. The translator is installed before backend
initialization, including on Android. SoundCloud HTTP/network codes and OAuth
service error descriptions are kept separately in `state.serviceErrorDetails`;
response bodies and tokens are not copied into user-facing messages.

Settings labels use wrapping and width constraints to accommodate both languages.
Language changes do not reload the QML engine or interrupt playback.

## Validation

The debug preset build and backend localization regression tests cover English
startup statuses, validation errors, switching back to Russian, and preservation
of the original OAuth service description outside the translated message.
Catalog coverage is checked for all `sangeTr()` calls. Targeted SoundCloud,
updater, lyrics and component tests run with the offscreen Qt platform; native
layout checks on Windows and Android remain separate platform verification.
