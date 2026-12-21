![Native Emulators](cover.png)

[English](README.md) · **RU**

[OpenATM](https://github.com/listyque/OpenATM/blob/main/README.ru.md)　 · 　[Project X](https://github.com/listyque/OpenATM-ProjectX/blob/main/README.ru.md)　 · 　[XGB35](https://github.com/listyque/xgb35-firmware)　 · 　[Эмуляторы](https://github.com/listyque/OpenATM-Native-Emulators/blob/main/README.ru.md)　 · 　[Порты игр](https://github.com/listyque/OpenATM-Game-Ports/blob/main/README.ru.md)

---

# OpenATM Native Emulators

Коллекция портов эмуляторов для портативных консолей OpenATM. В таблице отмечен ход разработки и тестирования. Доступные сборки публикуются отдельно в Releases.

| Проект | Система | Над чем работаем |
| --- | --- | --- |
| **ATM PSX** | PlayStation | Рекомпиляция в ARMv7 и вывод через SGX |
| **N64 Native** | Nintendo 64 | Проверка на обеих приставках |
| **ATM PSP** | PlayStation Portable | Эксперименты с исполнением кода на ARMv7 и графикой |
| **ATM GC** | GameCube | Экспериментальная трансляция PowerPC |

## Исходники

| Компонент | Срез | Состав |
| --- | --- | --- |
| [N64 Native](n64-native/) | 547355c | Интерпретатор MIPS, JIT ARM, статический транслятор, звук и рендерер SGX |
| [ATM PSX](atm-psx/) | 9785218 | CPU, GTE, SPU, CD, рендерер и очередь LCD |
| [OpenATM Retro](frontend/) | a8b53d11 | Общая оболочка |
| [PCSX-ReARMed](pcsx-rearmed/) · [Nintendo DS](nds/) | 781f0b37 · 00829f58 | Патчи портов |
| [ParaLLEl N64](n64/) · [PPSSPP](psp/) | 7b340947 · 84fd67f | Патчи портов |

[Проверки без ROM и сборка для ARM](BUILD.md). ATM PSP и ATM GC пока экспериментальные. Патчи PPSSPP относятся к отдельному порту.

## На приставке · Nintendo 64

Число показанных кадров в секунду на коротких игровых отрезках. Обе приставки работали со звуком, без пропуска кадров и интерполяции.

| Сцена | XGB35 · 480 × 360 | Project X · 800 × 480 |
| --- | ---: | ---: |
| Super Mario 64 · у замка | **60,02** | **60,11** |
| Mario Kart 64 · гонка | **60,02** | **60,02** |
| Ocarina of Time · деревня Кокири | **54,04** | **49,06** |

На Project X переход к 480 × 360 в деревне Кокири поднял результат до **53,48 FPS**.

<details>
<summary>Как читать результаты</summary>

Каждый замер охватывает 180 видеопрерываний после воспроизведения записанного ввода. Для Mario 64 и Mario Kart применены патчи UN64 на 60 FPS, для Zelda — OoT-HFR. Результаты относятся к указанным сценам и версиям с патчами. В других локациях и на оригинальных картриджах скорость может отличаться.

</details>

## Как сообщить о проблеме

Укажите приставку, версию эмулятора, регион игры, патчи, разрешение и короткую последовательность действий для воспроизведения ошибки. Не прикладывайте ROM, BIOS и личные сохранения.

## Загрузки

Пакеты появятся в разделе [Releases](https://github.com/listyque/OpenATM-Native-Emulators/releases). Сейчас в этом репозитории нет опубликованных сборок.
