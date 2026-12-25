#pragma once

#include <QStringList>
#include "theme_i18n.h"

struct LText {
    QString uk;
    QString en;
    QString get() const { return pt::tr(uk, en); }
    bool isEmpty() const { return uk.isEmpty() && en.isEmpty(); }
};

struct Tool {
    QString id;
    LText name;
    LText detail;
    LText hint;
    LText badge;
    QString shortcut;
    QString icon;
    LText actionLabel;
    QString executable;
    QStringList args = {};
    bool allowShortcut = true;
    bool quickLaunch = false;
};

inline const QList<Tool> captureTools = {
    {
        "OCR",
        {"Текст з екрана (OCR)", "Screen Text (OCR)"},
        {"Виділіть будь-яку ділянку екрана — розпізнаний текст одразу опиниться в буфері обміну.",
         "Select any screen region — recognized text is copied straight to your clipboard."},
        {"Працює поверх відео, манґи, ігор і скриншотів (українська, англійська, російська).",
         "Works over videos, manga, games, and screenshots (Ukrainian, English, Russian)."},
        {"Гаряча клавіша", "Shortcut"},
        "Meta+Shift+T", "edit-select-text",
        {"Виділити область", "Select Region"},
        {}, {}, true, true
    },
    {
        "Pin",
        {"Знімок поверх вікон", "Pin Snapshot on Top"},
        {"Закріпіть статичний фрагмент екрана або зображення поверх усіх інших програм.",
         "Pin a static screen capture or image floating above all other windows."},
        {"У закріпленому вікні: Ctrl+C — копіювати знімок, Esc — закрити.",
         "In the pinned window: Ctrl+C copies the snapshot, Esc closes it."},
        {"Гаряча клавіша", "Shortcut"},
        "Meta+Shift+P", "window-pin",
        {"Виділити область", "Select Region"},
        {}, {}, true, true
    },
    {
        "live",
        {"Жива область екрана", "Live Screen Crop"},
        {"Створіть плаваюче міні-вікно, яке в реальному часі транслює обрану частину іншого вікна чи екрана.",
         "Pin a live always-on-top mirror of any cropped region from another window or screen."},
        {"Коліщатко миші змінює розмір, перетягування рухає вікно, кнопка × зупиняє трансляцію.",
         "Scroll wheel resizes, dragging moves the overlay, and × stops the PipeWire stream."},
        {"PipeWire + Portal", "PipeWire + Portal"},
        "Meta+Shift+M", "video-display",
        {"Обрати область", "Choose Region"},
        "live", {}, true, true
    }
};

inline const QList<Tool> desktopTools = {
    {
        "shelf",
        {"Кишеня для файлів (Drag Shelf)", "Universal Drag Shelf"},
        {"Плаваюча полиця поверх вікон: збирайте файли з різних тек, перейменовуйте копії, конвертуйте зображення або пакуйте в ZIP і перетягуйте разом.",
         "Floating always-on-top shelf: collect files across apps, rename copies, convert images or zip them, then drag everything out together."},
        {"Потягніть файл і швидко струсніть мишею вліво-вправо, щоб відкрити полицю, або натисніть гарячу клавішу.",
         "Start dragging a file and shake the mouse horizontally to summon the shelf, or press the shortcut."},
        {"Фон + жест мишею", "Background + Shake"},
        "Meta+Shift+D", "folder-open",
        {"Відкрити полицю", "Open Shelf"},
        "shelf", {}, true, true
    },
    {
        "paste",
        {"Розумний буфер обміну", "Smart Clipboard"},
        {"Історія скопійованих файлів із перетягуванням, швидке збереження зображень у PNG, шляхи для термінала, таблиці → Markdown і файли → ZIP.",
         "Draggable copied-file history, clipboard image to PNG, shell-quoted paths, TSV/CSV tables to Markdown, and files to ZIP."},
        {"У фоні автоматично запам'ятовує файли, скопійовані в Dolphin (Ctrl+C).",
         "Automatically records files copied in Dolphin (Ctrl+C) in the background."},
        {"Фонова служба", "Background Service"},
        "Meta+Shift+V", "edit-paste",
        {"Відкрити буфер", "Open Clipboard"},
        "paste", {}, true, true
    },
    {
        "telegram",
        {"Зображення як файл для Telegram", "Telegram Image as Document"},
        {"Готує зображення з буфера обміну як локальний файл без стиснення й переводить фокус на Telegram.",
         "Prepares a clipboard image as an uncompressed local file URL and focuses Telegram."},
        {"Автоматичного надсилання немає — просто натисніть Ctrl+V у потрібному чаті.",
         "No auto-sending — just press Ctrl+V in your chosen chat."},
        {"Швидка дія", "Quick Action"},
        "Meta+Shift+G", "telegram",
        {"Підготувати файл", "Prepare File"},
        "paste", {"--telegram"}, true, false
    },
    {
        "look",
        {"Швидкий перегляд (Quick Look)", "Quick Look Preview"},
        {"Миттєвий перегляд EPUB, PDF, PSD, SVG, відео, архівів, коду, Markdown, шрифтів і 3D-моделей без запуску важких програм.",
         "Instant preview for EPUB, PDF, PSD, SVG, video, archives, code, Markdown, fonts, and 3D models without launching heavy apps."},
        {"Стрілки ← / → гортають сусідні файли в теці, Пробіл або Esc закриває вікно.",
         "Left / Right arrows browse adjacent files; Space or Esc closes the preview."},
        {"Окреме вікно + Dolphin", "Viewer + Dolphin"},
        "Meta+Shift+O", "document-preview",
        {"Вибрати файл…", "Choose File…"},
        "look", {}, true, true
    },
    {
        "dolphin",
        {"Розширення Dolphin і Gwenview", "Dolphin & Gwenview Hooks"},
        {"Додає Space для Quick Look (у т.ч. під час перетягування), Ctrl+V зображення → PNG, скрабінг відео по наведенню та Ctrl+Shift+O OCR у Gwenview.",
         "Adds Space for Quick Look (including during drag), Ctrl+V image → PNG, video thumbnail hover scrubbing, and Ctrl+Shift+O OCR in Gwenview."},
        {"Працює через окремі пункти меню «Dolphin (PowerToys)» та «Gwenview (PowerToys)» — системні файли не змінюються.",
         "Runs via opt-in “Dolphin (PowerToys)” and “Gwenview (PowerToys)” launchers — system files stay untouched."},
        {"Плагін (opt-in)", "Opt-in Plugin"},
        {}, "system-file-manager",
        {"Налаштувати й відкрити", "Configure & Launch"},
        "dolphin", {}, false, false
    },
    {
        "search",
        {"Пошук за вмістом і KRunner", "Content Search & KRunner"},
        {"Повнотекстовий пошук усередині EPUB, HTML, FB2, Markdown і текстових файлів у вибраних теках.",
         "Full-text search inside EPUB, HTML, FB2, Markdown, and text files across user-selected folders."},
        {"Відкрийте вікно, додайте потрібні теки й оновіть індекс — після цього результати з'являться прямо в KRunner (Alt+Space).",
         "Add your folders and refresh the local index — matches then appear right inside KRunner (Alt+Space)."},
        {"KRunner + вікно", "KRunner + UI"},
        "Meta+Shift+F", "edit-find",
        {"Відкрити пошук", "Open Search"},
        "search", {}, true, true
    }
};

inline const QList<Tool> fileTools = {
    {
        "files",
        {"Універсальні дії з файлами", "Universal File Actions"},
        {"Надсилання в Telegram із підтвердженням, копіювання SHA-256, локальний HTTP-сервер із QR-кодом і пошук дублікатів.",
         "Send to Telegram with confirmation, copy SHA-256, share via local ephemeral HTTP + QR code, and find duplicates."},
        {"Доступно в Dolphin: ПКМ по файлу або теці → «PowerToys — Файли».",
         "Available in Dolphin: Right-click any file or folder → “PowerToys — Files”."},
        {"ПКМ у Dolphin", "Dolphin Right-Click"},
        {}, "folder",
        {"Відкрити вікно", "Open Tool"},
        "files", {}, false, false
    },
    {
        "images",
        {"Обробка зображень", "Image Tools"},
        {"Конвертація в PNG/WebP/AVIF, видалення фону (GrabCut), AI-збільшення (RealESRGAN), OCR, очищення EXIF і стиснення до точного розміру.",
         "Convert to PNG/WebP/AVIF, remove background (GrabCut), local AI upscaling (RealESRGAN), OCR, strip EXIF, and target-size compression."},
        {"Доступно в Dolphin: ПКМ по зображенню → «PowerToys — Зображення». Оригінали не перезаписуються.",
         "Available in Dolphin: Right-click an image → “PowerToys — Images”. Originals are never overwritten."},
        {"ПКМ у Dolphin", "Dolphin Right-Click"},
        {}, "image-x-generic",
        {"Відкрити вікно", "Open Tool"},
        "images", {}, false, false
    },
    {
        "video",
        {"Обробка відео (NVENC / FFmpeg)", "Video Tools (NVENC / FFmpeg)"},
        {"Апаратне перекодування через NVIDIA NVENC, витягування аудіо й субтитрів, створення GIF, стиснення до 50 МБ та аркуш кадрів 4×4.",
         "Hardware NVIDIA NVENC transcoding, lossless audio & subtitle extraction, GIF creation, 50 MB compression, and 4×4 contact sheets."},
        {"Доступно в Dolphin: ПКМ по відео → «Відео · PowerToys».",
         "Available in Dolphin: Right-click a video → “Video · PowerToys”."},
        {"ПКМ у Dolphin", "Dolphin Right-Click"},
        {}, "video-x-generic",
        {"Відкрити вікно", "Open Tool"},
        "video", {}, false, false
    },
    {
        "books",
        {"Інструменти для книг EPUB", "EPUB Book Tools"},
        {"Витягування й заміна обкладинки, редагування метаданих, перевірка структури, аудит українського тексту та локальний переклад.",
         "Extract or replace covers, edit metadata, validate EPUB structure, audit Ukrainian text, and send to local translator."},
        {"Доступно в Dolphin: ПКМ по EPUB → «Інструменти EPUB». Зміни зберігаються в окрему копію.",
         "Available in Dolphin: Right-click an EPUB → “EPUB Tools”. Edits are saved to a separate copy."},
        {"ПКМ у Dolphin", "Dolphin Right-Click"},
        {}, "application-epub+zip",
        {"Відкрити вікно", "Open Tool"},
        "books", {}, false, false
    },
    {
        "archive",
        {"Вкладені архіви (ZIP / TAR / EPUB)", "Nested Archive Editor"},
        {"Редагування файлів усередині вкладених архівів через Kate або Ark з автоматичним безпечним перепакуванням і резервною копією.",
         "Edit files inside nested archives via Kate or Ark with safe automatic repacking, symlink protection, and backups."},
        {"Доступно в Dolphin: ПКМ по архіву → «Редагувати вміст вкладених архівів…».",
         "Available in Dolphin: Right-click an archive → “Edit nested archive contents…”."},
        {"ПКМ у Dolphin", "Dolphin Right-Click"},
        {}, "package-x-generic",
        {"Відкрити вікно", "Open Tool"},
        "archive", {}, false, false
    }
};

inline const QList<Tool> layoutTools = {
    {
        "layouts",
        {"Менеджер профілів вікон", "Window Layout Manager"},
        {"Зберігайте власні розташування вікон KWin, відновлюйте їх із масштабуванням під екран і автоматичним запуском відсутніх програм.",
         "Save named KWin window layouts, restore them scaled to any monitor resolution, and auto-launch missing apps."},
        {"Координати зберігаються відносно робочої області монітора.",
         "Coordinates are stored relative to each monitor's usable maximize area."},
        {"KWin", "KWin"},
        "Meta+Shift+L", "preferences-desktop-virtual",
        {"Керувати профілями", "Manage Layouts"},
        "layouts", {}, true, true
    },
    {
        "daily",
        {"Профіль: Щоденний", "Preset: Everyday"},
        {"Waterfox (70% ліворуч) + Telegram (30% праворуч).",
         "Waterfox (70% left) + Telegram (30% right)."},
        {"Якщо програма ще не відкрита — запуститься автоматично.",
         "Missing apps are launched automatically."},
        {"Профіль 1", "Preset 1"},
        "Meta+Ctrl+1", "user-home",
        {"Застосувати", "Apply"},
        "layouts", {"--preset", "1"}, true, false
    },
    {
        "translate",
        {"Профіль: Переклад", "Preset: Translation"},
        {"Чотири вікна браузера сіткою 2×2 на весь екран.",
         "Four browser windows arranged in a 2×2 grid."},
        {"Зручно для паралельної роботи з кількома сесіями перекладу.",
         "Great for parallel translation or side-by-side comparison."},
        {"Профіль 2", "Preset 2"},
        "Meta+Ctrl+2", "applications-education-language",
        {"Застосувати", "Apply"},
        "layouts", {"--preset", "2"}, true, false
    },
    {
        "develop",
        {"Профіль: Розробка", "Preset: Development"},
        {"Antigravity (60% ліворуч), Tern (40% зверху праворуч) і Dolphin (40% знизу праворуч).",
         "Antigravity (60% left), Tern (40% top-right), and Dolphin (40% bottom-right)."},
        {"Швидке повернення до робочого коду після перемикання задач.",
         "Snap back to your coding workspace in one shortcut."},
        {"Профіль 3", "Preset 3"},
        "Meta+Ctrl+3", "applications-development",
        {"Застосувати", "Apply"},
        "layouts", {"--preset", "3"}, true, false
    },
    {
        "monitor",
        {"Профіль: Моніторинг", "Preset: Monitoring"},
        {"Термінал Konsole ліворуч, btop зверху праворуч і nvtop знизу праворуч.",
         "Konsole terminal on the left, btop top-right, and nvtop bottom-right."},
        {"Огляд навантаження CPU, пам'яті та відеокарти в одному натисканні.",
         "Instant CPU, memory, and GPU monitoring layout."},
        {"Профіль 4", "Preset 4"},
        "Meta+Ctrl+4", "utilities-system-monitor",
        {"Застосувати", "Apply"},
        "layouts", {"--preset", "4"}, true, false
    }
};
