<?hh

use namespace HH\Lib\C;
use namespace HH\Lib\Vec;

final class QueueInference {
  const type TNode = dict<arraykey, mixed>;

  private static async function genFrontier(
    vec<(string, this::TNode, string, keyset<string>)> $_frontier,
    dict<string, ?this::TNode> $asts,
    dict<string, string> $paths,
    keyset<string> $resolved,
  ): Awaitable<(dict<string, ?this::TNode>, dict<string, string>, keyset<string>)> {
    return tuple($asts, $paths, $resolved);
  }

  private static function children(
    ?this::TNode $_node,
    string $_key,
  ): vec<this::TNode> {
    return vec[];
  }

  private static function childEntries(
    string $_file,
    this::TNode $_node,
    string $_path,
    keyset<string> $_ancestors,
  ): vec<(string, this::TNode, string, keyset<string>)> {
    return vec[];
  }

  public static async function genCollect(
    vec<(string, this::TNode, string)> $seeds,
  ): Awaitable<vec<string>> {
    $rows = vec[];
    $asts = dict[];
    $paths = dict[];
    $resolved = keyset[];
    // Inferring the queue element type exercises joins of like types in the loop.
    $queue = Vec\map(
      $seeds,
      $seed ==> tuple($seed[0], $seed[1], $seed[2], keyset[]),
    );
    $offset = 0;
    while ($offset < C\count($queue)) {
      $end = C\count($queue);
      $frontier = Vec\slice($queue, $offset, $end - $offset);
      list($asts, $paths, $resolved) =
        await self::genFrontier($frontier, $asts, $paths, $resolved);
      for ($i = $offset; $i < $end; $i++) {
        list($file, $type, $path, $ancestors) = $queue[$i];
        $ast = $asts[$file];
        $type = $ast ?? $type;
        $name = ($type['name'] ?? null) as ?string;
        $identity = $file.':'.($name ?? $path);
        if (C\contains($ancestors, $identity)) {
          $rows[] = $path;
          continue;
        }
        if ($name is nonnull && $ast is nonnull) {
          $replacement = ($ast[$name] ?? null) as ?dict<_, _>;
          if ($replacement is nonnull) {
            $ancestors[] = $identity;
            $queue[] = tuple($file, $replacement, $path, $ancestors);
            continue;
          }
          $import = $paths[$name] ?? null;
          if ($import is nonnull) {
            $ancestors[] = $identity;
            $queue[] = tuple($import, $type, $path, $ancestors);
            continue;
          }
        }
        $ancestors[] = $identity;
        foreach (self::children($type, 'types') as $branch) {
          $queue[] = tuple($file, $branch, $path, $ancestors);
        }
        $queue = Vec\concat(
          $queue,
          self::childEntries($file, $type, $path, $ancestors),
        );
      }
      $offset = $end;
    }
    return $rows;
  }
}
