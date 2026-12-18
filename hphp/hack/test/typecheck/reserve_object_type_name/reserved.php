//// non_generic_class.php
<?hh
namespace NonGenericObject;
class Object {}

//// class.php
<?hh
namespace ObjectDeclaration;
class Object<T> {}

//// newtype.php
<?hh
namespace ObjectAliasDeclaration;
newtype object = int;

//// type_alias.php
<?hh
namespace ObjectTransparentAliasDeclaration;
type object = int;
