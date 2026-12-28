# اختبارات مولّد الكود x64 في DarkBASIC Pro

## التشغيل من جذر المستودع

استخدم بيئة PowerShell المجهزة لبناء المشروع. اترك `DBP_UPDATE_GOLDENS` غير معرّف أثناء التحقق حتى لا تتغير المخرجات المرجعية.

```powershell
cmake --preset windows-x64-release
$build = 'out/build/windows-x64-release'
$exe = "$build/bin/Release/dbp_tests.exe"
cmake --build $build --config Release --target dbp_tests dbp_codegen_seed_generator dbp_codegen_corpus_runner
python -B tests/codegen/test_run_codegen_tests.py
python -B tests/codegen/run_codegen_tests.py --exe $exe --workers 3 --out "$build/codegen/isolated"
python -B tests/codegen/run_codegen_tests.py --mode corpus --exe $exe --workers 3 --out "$build/codegen/corpus"
& $exe '--gtest_filter=*Codegen*:*CodeGenerationSession*:*ASTCodeGen*:*UdtArrayStringWidth*' --gtest_shuffle --gtest_random_seed=7321
```

يشغّل Python كل اختبار في عملية مستقلة ويكتب `codegen_report.json` ونسختي Markdown وHTML. يفشل التشغيل عند غياب النتيجة المطلوبة أو تكرارها أو تخطّي الاختبار. اختبارات GoogleTest المعزولة تعمل في مجلدات مؤقتة مع تعطيل تحديث المراجع. التشغيل المشترك بترتيب عشوائي يكشف أثر الحالة المتبقية من الاختبارات السابقة.

لتشغيل جميع اختبارات المشروع، ابنِ جميع الأهداف أولًا لتوفير إضافات التشغيل. يسجّل CMake اختبارات مشغّل Python في CTest عند العثور على المفسّر.

```powershell
cmake --build $build --config Release
ctest --test-dir $build -C Release --output-on-failure
```

## ما الذي تثبته الاختبارات؟

| الملف | ما يُفحص |
|---|---|
| `CodegenHarness.{h,cpp}` | يعزل سياق كل مقتطف ويجمع التشخيصات وقائمة DBM وبايتات الآلة والمراجع. تُحمّل ملفات Core وText للحالات التي تتطلب أوامرها. |
| `test_codegen_golden.cpp` | يطابق كل ملف مصدر في `goldens/` مع ملف `.expected` بعد نجاح التجميع. |
| `test_codegen_oracles.cpp` | يفحص أهداف الفروع ومواضع المراجع وأنواعها وعروضها، وسلامة منطقة الحماية، وحتمية الإصدار، وبداية البرنامج ونهايته. |
| `test_codegen_edge_cases.cpp` | يتحقق من الإبلاغ عن الفشل، وإيقاف الإصدار عند رفض كتل غير مكتملة، وإعادة تهيئة حالة المترجم عند تكرار استخدام الذاكرة. |
| `test_codegen_headless.cpp` | يختبر التجميع المتكرر. يقيس التخصيصات الحية على كومة العملية عبر `HeapWalk` بعد 12 جولة إحماء و80 تجميعة مقيسة، ويقيس المقابض والذاكرة المقيمة في اختبارين مستقلين. |
| `test_codegen_instruction_matrix.cpp` | يختبر إصدار التعليمات وفرادَة المعرّفات الداخلية وتسجيل الأوامر العامة مع التحميل الزائد ورفض التوقيع المكرر. |
| `test_codegen_language_matrix.cpp` | يجمع أمثلة بسيطة ومتداخلة ويفحص ثبات النتائج وحدود البنى اللغوية. |
| `test_codegen_udt_array_string_width.cpp` | يتحقق من عرض مؤشرات السلاسل عند النسخ العميق لعناصر مصفوفات الأنواع المعرّفة من المستخدم. |

يُسجّل `UpdateMCBRefData` معلومات الربط. تُقارن مواضع المراجع بأهدافها قبل تنفيذ البرنامج. تُكتب العناوين النهائية عند التشغيل، وقد تبقى بايتات `FF` في المواضع المخصصة لها حتى تلك المرحلة. تقتصر فحوص DBM على خصائص محددة ولا تفكّك جميع التعليمات. راجع `tests/conformance/run-conformance.Tests.ps1` لتشغيل برامج فعلية والتحقق من نتائجها.

## المدخلات المولّدة

يولّد `fuzz/codegen_seed_generator.cpp` مدخلات ببذرة ثابتة. يقرأ المشغّل `manifest.json` ويطابقه مع ملفات `.dba` في المجلد. لتجربة التوليد دون تغيير الملفات المتتبعة شغّل الأمر التالي.

```powershell
python -B tests/codegen/run_codegen_tests.py --mode corpus --exe $exe --regenerate --corpus "$build/codegen/seeds" --out "$build/codegen/generated"
```

- يتطلب المدخل `valid` تجميعًا سليمًا. رفضه فشل حتى مع وجود رسالة تشخيص.
- قد تبقى صيغة `mutant` صالحة بعد التحوير. يُقبل التجميع السليم أو الرفض المصحوب بتشخيص. استخدم اختبارًا سلبيًا صريحًا للصيغ التي يجب رفضها دائمًا.
- يفشل أي مدخل عند انتهاك حدود الذاكرة أو تعطل العملية أو انتهاء المهلة. يختبر `fuzz/dbp_codegen_fuzzer.cpp` مسار التجميع باستخدام libFuzzer في بناء Clang، ويتولى `fuzz/run-codegen-corpus-smoke.ps1` تشغيل الفحص المحدود.

## تغيير المخرجات المرجعية

عند تغيير التوليد عمدًا، افحص أول اختلاف وتحقق من سلوك البرنامج قبل تحديث المرجع المعني. شغّل `dbp_tests.exe` مباشرة مع مرشح `CodegenGoldens/*MatchesStoredGolden/<اسم الحالة>` ومتغير `DBP_UPDATE_GOLDENS=1` لهذه العملية فقط. راجع `git diff -- tests/codegen/goldens` ثم أعد الاختبار مع تعطيل التحديث.
