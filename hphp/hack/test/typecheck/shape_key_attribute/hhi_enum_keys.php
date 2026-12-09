<?hh

<<__AllowUncheckedEnumValues>>
enum ImportedKind: int {
  use HH\TypeStructureKind;
  LOCAL = 1000;
}

enum SourceKind: int {
  ZERO = 0;
}

function hint(shape(HH\TypeStructureKind::OF_INT => int) $s): void {}

function ordinary_uses(): dict<HH\TypeStructureKind, int> {
  $_ = shape(SourceKind::ZERO => 1);
  $_ = shape(ImportedKind::LOCAL => 1);
  return dict[HH\TypeStructureKind::OF_INT => 1];
}

function shape_key_uses(): void {
  $s = shape(
    HH\TypeStructureKind::OF_INT => 1,
    HH\TypeStructureKind::OF_STRING => 2,
  );
  $_ = shape(ImportedKind::OF_INT => 1);
  $_ = $s[HH\TypeStructureKind::OF_INT];
  $s[HH\TypeStructureKind::OF_STRING] = 42;
  $_ = Shapes::idx($s, HH\TypeStructureKind::OF_INT);
  $_ = shape(HH\MemoizeOption::KeyedByIC => 1);
}
