# Output Color Policy 전환 메모: Display P3 / SDR, BT.2020 / PQ

## 배경 / 맥락

GitHub 리뷰 논의에서 리포지토리 오너(`zmz125000`)가 다음과 같은 방향을 제안함:

- **문제**: 8/10bit 양자화에는 `BT.2020` 색역이 너무 넓음.
- **방향**: 표준에 맞춰 `auto` 모드에서 **Display P3 / SDR**, **BT.2020 / PQ(HLG)**로 전환 검토.

기존 `src/native/output_color.h`의 설계 의도:
- 비확장(non-extended) BT.709 입력이 F32 처리(리사이즈 등) 중 의도치 않게 BT.2020으로 바뀌지 않도록 방지.
- `auto` 모드에서는 PQ/HLG 출력(`hdr_precision`)뿐만 아니라 `hdr_input`이나 `scrgb`도 모두 `BT.2020`으로 승격.
- `preserve`(`strict`) 모드에서는 `policy.destination`이 `source_primaries`를 따르도록 유지. (P3 PQ/HLG JXL 입력의 경우 디코더 출력이 BT.2020 working gamut이므로 `rematrix()`로 다시 Display P3로 변환됨.)

---

## 1. 핵심 로직 수정 대상

### `src/native/output_color.h` (`output_color::resolve`, lines 48–75)

현재 `auto` 모드(`!policy.strict`)에서 `policy.hdr_precision || hdr_input` 및 `scrgb` (`o.convert_gamut`)가 모두 `UHDR_CG_BT_2100`으로 귀결됨.

```cpp
// 현재 코드 (64~72줄)
} else if(scrgb) {
    if(policy.strict || o.convert_gamut)policy.destination=UHDR_CG_BT_2100;
} else if((policy.hdr_precision || hdr_input) && !policy.strict) {
    policy.destination=UHDR_CG_BT_2100;
} else if(source==P::bt2020)policy.destination=UHDR_CG_BT_2100;
else if(source==P::display_p3)policy.destination=UHDR_CG_DISPLAY_P3;
else if(source==P::bt709 && !extended)policy.destination=UHDR_CG_BT_709;
```

**수정 방향:**
- `output_color` 내부에 `sdr_output(o.target)` 헬퍼 추가 (`jpeg`, `jxl`, `avif`, `png`, `webp`).
- 타겟 종류에 따라 목적 색역을 분리:
  - **PQ / HLG 출력 (`policy.hdr_precision`)**: 기존대로 `UHDR_CG_BT_2100` 유지 (표준 BT.2020/PQ·HLG).
  - **SDR 출력 (`sdr_output(o.target)`) + `auto` 모드**:
    - HDR 입력(`hdr_input`), `scrgb` (`o.convert_gamut`), `BT.2020` 소스, `extended` BT.709는 `UHDR_CG_DISPLAY_P3`로 매핑.
    - 일반 비확장 BT.709 SDR 입력은 기존대로 `UHDR_CG_BT_709` 유지.
    - Display P3 SDR 입력은 기존대로 `UHDR_CG_DISPLAY_P3` 유지.
  - **`preserve` (`policy.strict`) 모드**: 기존대로 `source_primaries` 유지 (BT.2020 유지가 필요하면 `preserve` 또는 명시적 `--export-color-space bt2020` 사용).

> 참고: `output_color::rematrix()` (lines 79–97)는 이미 `UHDR_CG_BT_2100 -> UHDR_CG_DISPLAY_P3` 변환을 지원하며, `src/converter.cpp` (lines 914–918)에서 톤매핑 전에 실행되므로 파이프라인 자체는 그대로 동작함.

---

## 2. 구현 전 결정할 경계 케이스 체크리스트

- [ ] **Gain-map 타겟 (`jpeg_gainmap`, `avif_gainmap`, `jxl_gainmap`)**:
  - JPEG/AVIF gain-map의 SDR base도 8/10bit로 양자화됨.
  - `auto`에서 **Display P3**로 내릴지, HDR 출력으로 보고 **BT.2020**을 유지할지 결정. (현재는 `hdr_input` 조건에 걸려 `BT.2020`.)
- [ ] **`jxl_linear` 타겟**:
  - float16/32 선형 저장이라 8/10bit 양자화 문제가 없으므로, HDR 입력 시 **BT.2020** 유지 권장.
- [ ] **BT.2020 SDR → SDR**:
  - `auto`에서 8/10bit 양자화를 고려해 **Display P3**로 내릴지, `preserve`와 동일하게 **BT.2020**을 유지할지 결정.
- [ ] **애니메이션 fallback (`src/converter.cpp` line 430)**:
  - `const auto gamut = policy.destination.value_or(source.wide_gamut ? UHDR_CG_BT_2100 : UHDR_CG_BT_709);`
  - SDR 애니메이션에서 `policy.destination`이 비어 있을 때의 fallback도 `UHDR_CG_DISPLAY_P3`로 맞출지 결정.

---

## 3. 테스트 수정 위치

`auto` 모드에서 HDR → SDR 출력이 `BT.2020`이라고 단언하는 테스트를 `Display P3` 기준으로 업데이트:

- [ ] `tests/conversion.cpp` (lines 532–536): BT.2020 PQ → `Target::avif` (SDR, 톤매핑 전/후) 기대 색역 (`UHDR_CG_BT_2100` → `UHDR_CG_DISPLAY_P3`)
- [ ] `tests/conversion.cpp` (lines 604–614): P3 PQ → `Target::png` + `Space::automatic` 기대 색역 (`"BT.2020"` → `"Display P3"`, `Target::jxl_linear`와 분리)
- [ ] `tests/conversion.cpp` (lines 2085–2095): BT.2020 PQ → MPCVR SDR PNG (`png.primaries == 9` → `12`)
- [ ] `tests/gain_map.cpp` (lines 216–218): gain-map 타겟도 Display P3로 바꿀 경우 `"Full reconstruction should default to BT.2020"` 검증 업데이트

---

## 4. UI · CLI · 문서 수정 위치

*"HDR 입력의 톤매핑 SDR도 BT.2020이 기본"*이라고 적혀 있는 설명들을 함께 수정:

- [ ] `src/gui/window.cpp` (line 1506): `autoColor_->setToolTip(...)`
- [ ] `src/main.cpp` (line 64): `--export-color-space` 도움말
- [ ] `docs/conversion-matrix.md` (lines 67–76, 142)
- [ ] `docs/cli.md` (line 110)
- [ ] `docs/desktop-gui.md` (line 106)
