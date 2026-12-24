# UI: старый рендер страницы (архив 2026-12-24)

Снимок `web/ui/` до переработки UI/UX по скелету (`web/ui/skeletons/index.html`).
Сохранён для возможности восстановления / сверки.

## Что здесь

Копия файлов `web/ui/` в рабочем состоянии на 2026-12-24 (включая
незакоммиченные правки темы Default): каркас страницы `index.html` со
встроенным CSS, рендер стрипов/блоков (`renderer.js`, `layout-model.js`),
экраны (`edit-screen.js`, `group-screens.js`, `auxfx-screen.js`,
`settings-screen.js`, `routing-screen.js`, `player.js`, …), тема
(`theme.js`, `theme-default.css`, `views.js`), базовые стили
(`reference.css`, `settings.css`, …).

## Структура страницы MIX в этом рендере

```
body (grid: top / subtop / mix-body / chip-rail)
  .top        .brand · .modes(7) · .grow · .top-meter (canvas + DSP/PDC/XRUN)
  .subtop     span.subtop-track
  .mix-body   grid 10fr | 13u
    .strip-lane > .deck > .stage > .strip × N   (стрип = абсолютные .block из шаблона)
    .mix-master > .master-strip-host(.strip) + .side-rail
  #chipRail   .chip-lane(.chip-track : .block.edit-block.chip > .ch-name) · .chip-mastercell
```

Стрипы здесь — не flex-колонка скелета, а набор `.block`
(`layout-model.js`: `strip-group` = meter/scale/fader + блоки panner/solo/led/mute/name),
позиционируемых абсолютно по координатам шаблона.

## Возврат

Скопировать нужные файлы обратно в `web/ui/` (перезаписать). C++-часть и
`web/ui/skeletons/` в архив не входят и остаются в проекте.
