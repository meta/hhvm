<?hh
namespace foo\foo;

const C = "foo\\foo\\C\n";
const I = 12;

class foo {
  const I = 32;
  const C = "foo\\foo\\foo::C\n";
}

namespace foo;
use \SplPriorityQueue;

const C = "foo\\C\n";
const I = 11;

class foo {
    const C = "foo\\foo::C\n";
    const I = 22;
    const C1 = C;
    const C2 = foo\C;
    const C3 = foo\foo::C;
    const C4 = \foo\C;
    const C5 = \foo\foo::C;
    const C6 = SplPriorityQueue::EXTR_DATA;
    const C7 = \E_ERROR;
}

class bar1 {
    public static $a1 = dict[I => 0];
    public static $a2 = dict[foo\I => 0];
    public static $a3 = dict[foo\foo::I => 0];
    public static $a4 = dict[\foo\I => 0];
    public static $a5 = dict[\foo\foo::I => 0];
    public static $a6 = dict[SplPriorityQueue::EXTR_DATA => 0];
    public static $a7 = dict[\E_ERROR => 0];
}

class bar2 {
    public static $a1 = dict[I => I];
    public static $a2 = dict[foo\I => I];
    public static $a3 = dict[foo\foo::I => I];
    public static $a4 = dict[\foo\I => I];
    public static $a5 = dict[\foo\foo::I => I];
    public static $a6 = dict[SplPriorityQueue::EXTR_DATA => I];
    public static $a7 = dict[\E_ERROR => I];
}

class bar3 {
    public static $a1 = dict[I => foo\I];
    public static $a2 = dict[foo\I => foo\I];
    public static $a3 = dict[foo\foo::I => foo\I];
    public static $a4 = dict[\foo\I => foo\I];
    public static $a5 = dict[\foo\foo::I => foo\I];
    public static $a6 = dict[SplPriorityQueue::EXTR_DATA => foo\I];
    public static $a7 = dict[\E_ERROR => foo\I];
}

class bar4 {
    public static $a1 = dict[I => SplPriorityQueue::EXTR_DATA];
    public static $a2 = dict[foo\I => SplPriorityQueue::EXTR_DATA];
    public static $a3 = dict[foo\foo::I => SplPriorityQueue::EXTR_DATA];
    public static $a4 = dict[\foo\I => SplPriorityQueue::EXTR_DATA];
    public static $a5 = dict[\foo\foo::I => SplPriorityQueue::EXTR_DATA];
    public static $a6 = dict[SplPriorityQueue::EXTR_DATA => SplPriorityQueue::EXTR_DATA];
    public static $a7 = dict[\E_ERROR => SplPriorityQueue::EXTR_DATA];
}

class bar5 {
    public static $a1 = dict[I => \E_ERROR];
    public static $a2 = dict[foo\I => \E_ERROR];
    public static $a3 = dict[foo\foo::I => \E_ERROR];
    public static $a4 = dict[\foo\I => \E_ERROR];
    public static $a5 = dict[\foo\foo::I => \E_ERROR];
    public static $a6 = dict[SplPriorityQueue::EXTR_DATA => \E_ERROR];
    public static $a7 = dict[\E_ERROR => \E_ERROR];
}

function oops($a = vec[foo\unknown]):mixed{}

<<__EntryPoint>> function main(): void {
echo "first\n";
echo C;
echo foo\C;
echo foo\foo::C;
echo foo::C;
echo \foo\foo::C;
echo SplPriorityQueue::EXTR_DATA . "\n";
echo \E_ERROR . "\n";
echo "second\n";
echo \foo\foo::C1;
echo \foo\foo::C2;
echo \foo\foo::C3;
echo \foo\foo::C4;
echo \foo\foo::C5;
echo \foo\foo::C6 . "\n";
echo \foo\foo::C7 . "\n";

\print_r(bar1::$a1);
\print_r(bar1::$a2);
\print_r(bar1::$a3);
\print_r(bar1::$a4);
\print_r(bar1::$a5);
\print_r(bar1::$a6);
\print_r(bar1::$a7);

\print_r(bar2::$a1);
\print_r(bar2::$a2);
\print_r(bar2::$a3);
\print_r(bar2::$a4);
\print_r(bar2::$a5);
\print_r(bar2::$a6);
\print_r(bar2::$a7);

\print_r(bar3::$a1);
\print_r(bar3::$a2);
\print_r(bar3::$a3);
\print_r(bar3::$a4);
\print_r(bar3::$a5);
\print_r(bar3::$a6);
\print_r(bar3::$a7);

\print_r(bar4::$a1);
\print_r(bar4::$a2);
\print_r(bar4::$a3);
\print_r(bar4::$a4);
\print_r(bar4::$a5);
\print_r(bar4::$a6);
\print_r(bar4::$a7);

\print_r(bar5::$a1);
\print_r(bar5::$a2);
\print_r(bar5::$a3);
\print_r(bar5::$a4);
\print_r(bar5::$a5);
\print_r(bar5::$a6);
\print_r(bar5::$a7);

oops();
}
