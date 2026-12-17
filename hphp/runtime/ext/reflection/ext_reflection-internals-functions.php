<?hh

/**
 * hphp_get_extension_info() - Internally used for getting extension's
 *                             information.
 *
 * @param string $name - Name of the extension
 * @return array - A map containing the extension's name, version, info string
 *                 ini settings, constants, functions and classes.
 */
<<__Native("NoInjection")>>
function hphp_get_extension_info(string $name)[]: darray<string, mixed>;

/**
 * hphp_invoke_method() - Used by ReflectionMethod to invoke a method and by
 *                        ReflectionFunction to invoke a closure.
 *
 * @param object $obj         - An instance of the class or null for a
 *                              static method.
 * @param class_or_classname<mixed> $class_or_name - The class, or its name.
 * @param string $name        - The name of the method.
 * @param Traversable $params - The parameters to pass to the method.
 * @return mixed - The result of the invoked method.
 */
<<__Native("NoInjection", "NoRecording")>>
function hphp_invoke_method(
  /* HH_FIXME[2049] Until HH\object is a Hack type. */
  ?\HH\object $obj,
  class_or_classname<mixed> $class_or_name,
  string $name,
  mixed $params,
): mixed;

/**
 * hphp_invoke_callable_named_args() - Reflection helper to call a function
 *                                     pointer or closure with named arguments.
 * @param object $callable    - The function pointer or closure to invoke.
 * @param Traversable $params - The positional parameters to pass to the function.
 * @param ?dict<string, mixed> $namedArgs - A dictionary mapping named arg name to value.
 * @return mixed - The result of the invocation.
 */
<<__Native("NoInjection", "NoRecording")>>
function hphp_invoke_callable_named_args(mixed $callable, mixed $params,
                                         ?dict<string, mixed> $namedArgs): mixed;

/**
 * hphp_create_object() - Used by ReflectionClass to create a new instance of an
 *                        object, including calling the constructor.
 *
 * @param class_or_classname<mixed> $class_or_name - The class, or its name.
 * @param array $params - The parameters to pass to the constructor.
 * @return object - The newly created object
 */
<<__Native("NoInjection")>>
function hphp_create_object(
  class_or_classname<mixed> $class_or_name,
  ?varray<mixed> $params,
/* HH_FIXME[2049] Until HH\object is a Hack type. */
)[defaults]: \HH\object;

/**
 * hphp_create_object_without_constructor() - Used by ReflectionClass to create
 *                                            a new instance of an object,
 *                                            without calling the constructor.
 *
 * @param class_or_classname<mixed> $class_or_name - The class, or its name.
 * @return object - The newly created object
 */
<<__Native("NoInjection")>>
function hphp_create_object_without_constructor(
  class_or_classname<mixed> $class_or_name,
/* HH_FIXME[2049] Until HH\object is a Hack type. */
)[]: \HH\object;

/**
 * hphp_get_property() - Used by ReflectionProperty to get the value of a
 *                       property on an instance of a class.
 *
 * @param object $obj  - The object to get the property from.
 * @param ?class_or_classname<mixed> $cls - The class the property is accessible
 *                       in, or null or "" for a public property.
 * @param string $prop - The name of the property.
 * @return mixed - The value of the property.
 */
<<__Native("NoInjection")>>
function hphp_get_property(
  /* HH_FIXME[2049] Until HH\object is a Hack type. */
  \HH\object $obj,
  ?class_or_classname<mixed> $cls,
  string $prop,
)[]: mixed;

/**
 * hphp_set_property() - Used by ReflectionProperty to set the value of a
 *                       property on an instance of a class.
 *
 * @param object $obj  - The object to set the property on.
 * @param ?class_or_classname<mixed> $cls - The class the property is accessible
 *                       in, or null or "" for a public property.
 * @param string $prop - The name of the property.
 * @param mixed $value - The value to set the property to.
 */
<<__Native("NoInjection")>>
function hphp_set_property(
  /* HH_FIXME[2049] Until HH\object is a Hack type. */
  \HH\object $obj,
  ?class_or_classname<mixed> $cls,
  string $prop,
  mixed $value,
)[write_props]: void;

/**
 * hphp_get_static_property() - Used by ReflectionProperty to get the value of a
 *                              static property on a class.
 *
 * @param class_or_classname<mixed> $class_or_name - The class, or its name.
 * @param string $prop - The name of the static property
 * @param bool $force  - Whether or not to get protected and private properties
 *                       (true) or only public ones (false)
 * @return mixed - The value of the property
 */
<<__Native("NoInjection")>>
function hphp_get_static_property(
  class_or_classname<mixed> $class_or_name,
  string $prop,
  bool $force,
)[read_globals]: mixed;

/**
 * hphp_set_static_property() - Used by ReflectionProperty to set the value of a
 *                              static property on a class.
 *
 * @param class_or_classname<mixed> $class_or_name - The class, or its name.
 * @param string $prop - The name of the static property
 * @param mixed $value - The value to set the property to
 * @param bool $force  - Whether or not to set protected and private properties
 *                       (true) or only public ones (false)
 */
<<__Native("NoInjection")>>
function hphp_set_static_property(
  class_or_classname<mixed> $class_or_name,
  string $prop,
  mixed $value,
  bool $force,
)[globals]: void;
