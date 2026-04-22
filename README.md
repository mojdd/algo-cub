# cub — محرر نصوص بـ OpenGL/GLFW

## تشغيل سريع (Windows)

المجلد `build/` يحتوي على `cub.exe` وملفات DLL الضرورية (من MSYS2) لتشغيل البرنامج **كما هو** دون تجميع.

1. من جذر المشروع: انسخ مجلد `build/` كاملاً (أو استنسخ المستودع وافتح `build/cub.exe`).

2. نفّذ `build/cub.exe`.

## البناء من المصدر

يلزم [MSYS2](https://www.msys2.org/) (أو بيئة MinGW-w64) مع `gcc`، `make`، `glfw3`، واعتماديات تخطيط العربية (انظر `Makefile`).

```bash
make
```

يُخْرج المشروع `build/cub.exe` (على Windows).

## مكونات

- C11، GLFW، OpenGL (مولّد GLAD مضمّن تحت `vendor/`)
- خطوط/عربي: `Makefile` يوضح `libraqm` وسلسلة HarfBuzz وغيرها

## أمان

لا تُضِف أبداً **رموز وصول** (مثل GitHub personal access token أو مفاتيح API) إلى المستودع. استخدم متغيرات بيئية محلية أو [GitHub Secrets](https://docs.github.com/en/actions/security-guides/encrypted-secrets) فقط.
