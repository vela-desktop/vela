# The Vela philosophy

Vela is a Linux desktop environment for power users who want to feel the
benefit of the hardware they paid for. Open a menu, drag a window between
displays, or switch away from a busy application. In those ordinary moments,
a faster machine should buy you something you can see and feel.

Our long-term goal is a complete desktop environment, comparable in scope
to KDE Plasma today. You should be able to install Vela, sign in and spend
your day there, with the essential parts of the desktop designed to work
together. Plasma gives us a sense of the scale of that ambition. We make
our own decisions about how the desktop should look and behave.

## Who we design for

We design for people who use their machines intensively and care about
control, precision and responsiveness. Someone who switches windows a
hundred times a day will notice a small delay a hundred times a day.

Designing for power users is compatible with simplicity. A good default
saves an experienced user time and gives a newcomer a good first session.
For example, someone discovering window snapping can hover over a maximize
button and see the available layouts. Someone who already knows the layout
they want can reach it from the keyboard. Both should get the same result.

We do not optimize the product around teaching someone to use a computer.
Where a common action is hard to discover or takes too many steps, improve
it for everyone.

## Modern, sharp, fluid

### Modern by default

A fresh installation should already feel like a finished design. Themes
let people express their taste. Nobody should need a collection of extensions
and a weekend of tweaking to get consistent typography, motion and controls.

That consistency reaches below the surface. The compositor draws window
decorations, the shell draws panels, and applications draw their own
controls. When those pieces meet on screen, their spacing, edges, colors
and motion should make sense together. We use Wayland, a scene we control,
a Vulkan renderer and Qt Quick to make decisions across those boundaries.
See [visual coherence](visual-coherence.md).

### Room for personal taste

We have strong opinions about how Vela should look. Someone who dislikes
our favorite theme should still have every reason to use the desktop.
A single choice should give them a complete look. They can then change
just the taskbar or Start menu and keep the rest.

A theme describes appearance. Vela supplies the controls, so choosing
a different look preserves keyboard navigation, focus and accessibility.
A person who turns off animation effects should see that choice respected
across the shell and applications, whatever theme they use.
See [themes](theme-system.md).

Keep the standard Settings view selective. Give the most useful choices
clear names and good defaults. Where people need finer control, consider
an advanced view. We can offer broad customization when we can keep it
working across releases. Automated tests for how options interact make
that practical. Hiding an option behind Advanced still leaves us responsible
for testing it.

### Sharp at the size people actually use

Consider the close button on a window at 125% scale. A diagonal stroke
that lands poorly on the pixel grid can make one arm of the cross look
heavier than the other. The source artwork can be perfectly symmetrical
and the result can still look wrong.

Judge the pixels that reach the display. Check small icons, glyphs,
hairlines and window edges at native and fractional scales. Move the
window between outputs with different pixel densities. Look for an extra
resampling step before adding detail to an asset. For X11 applications,
Vela maps client pixels directly to output pixels and lets applications
scale their content through Xft.dpi. See [the renderer](renderer.md).

### Fluid from input to presentation

A window should stay close to the pointer while you drag it. An animation
should take the same amount of time on a 60 Hz display and a 240 Hz display,
with more intermediate positions on the faster one. When both are plugged
in, each needs its own rhythm.

Vela predicts when a frame will be visible and evaluates motion for that
instant. With **late latching**, the compositor uses measured rendering time
and a safety margin to defer drawing until close to the next refresh.
That gives recent input a chance to make the frame. Start too late and the
frame misses its deadline. Measure input latency and missed refreshes
together, especially under load.

Responsiveness also means being able to leave a slow application. While
its next buffer is still busy, the compositor can keep showing the last
ready frame and let the rest of the desktop move. A useful stress test is
to open the switcher while one client is struggling.

## The user stays in control

Vela is a guest on a machine that may have several desktops installed.
**Using Vela must never interfere with another desktop session.** When
someone opens Add a device, Vela can request temporary Bluetooth visibility
for that operation. Changing the adapter's global visibility would affect
everyone using it. See [Bluetooth](bluetooth.md).

The same principle applies within a session. During a screen share, Vela
can silence notifications without rewriting the user's Do Not Disturb
preference. When sharing ends, their own choice still applies. Before
automating a setting, ask who owns it, how long the change should last
and what happens if the user changes it in the meantime.
See [screen sharing](screen-sharing.md).

### When something breaks

The first job after a failure is to help the person get back to work.
Recovery must work even if they never file a bug. Once the desktop is
usable again, offer a way to inspect the diagnostic report and decide
whether to share it. Keep the report local unless they choose to send it.
See [crash recovery](post-crash-notification.md) and [reporting](reporting.md).

## What we are willing to spend

Vela has no ambition to be a lightweight desktop. Modern machines have
substantial RAM, fast CPUs and capable GPUs. We want to use those resources
where they make the desktop noticeably better.

**If spending an extra 50 MB of RAM makes a frequent interaction
substantially better, we want to spend it.** The number is an example,
not a reservation or a target.

Consider what Vela does when you close a panel. It keeps the graphics
resources briefly so the panel can reopen quickly, then releases them.
The useful question is how much faster a second opening feels and how
long it makes sense to keep those resources around.

Applications need the same hardware. A cache that grows with every window
ever opened can eventually make switching windows slower. A GPU effect
that looks fine on an idle machine can take time away from a running game.
Keep useful state, bound its growth and decide when to release it. Preserve
live blur and visual quality on battery while eliminating work that produces
no visible change.

When proposing a tradeoff, explain it in terms a reviewer can reproduce.

1. Name the interaction and the improvement someone should notice.
2. Compare the same workload before and after on the same hardware. Include
   first use, repeated use and contention when they affect the result.
3. Report the cost alongside the benefit. For the panel example, show time
   to first frame, slow openings, retained memory and what happens under
   memory pressure.
4. Explain when the cost stops paying for itself. If a cheaper approach
   gives the same experience, use it.

See [performance](performance.md), [shell memory](shell-memory.md) and
[allocation policy](memory-allocation-policy.md) for implementation details.

### On battery

Unplugging a laptop should leave the desktop looking and moving as the
user chose. Animations are part of the baseline experience. Respect a
user's reduced-motion preference on any power source.

First look for work we can eliminate without changing what appears on
screen. Reconsider automatic reductions in motion only if measurements
on real laptops show that animations have a substantial effect on battery
life during everyday use. A difference in GPU utilization alone cannot
answer that question.

### Faster hardware, broad support

Prefer an optional fast path when a newer CPU can do useful work more
efficiently. Keep the existing path tested on the oldest supported CPUs
and check that both produce the same result. Raising the [hardware
baseline](hardware.md) is an exceptional decision. Weigh the improvement
against which machines would lose support and whether we can deliver
the benefit without excluding them.

## Decide where Vela needs control

We own the path from an application's buffer to the pixels on screen
because frame timing and sharpness depend on decisions along that entire
path. We still rely on wlroots for much of the machinery around it.

Audio calls for a different division of work. WirePlumber already remembers
the selected output and volume. When someone changes the output in Settings,
other audio tools should see the change, and Vela should reflect changes
made there. A second copy of that state would give the user two competing
answers to a simple question. Where will my music play?
See [audio](audio.md).

Before replacing a component, identify the behavior we need to guarantee,
where the existing component gets in the way and how we will test the
replacement. Count the cost of maintaining it for years.

## How we choose features

Community requests tell us where the desktop falls short. Evaluate each
proposal on its merits, even when many people ask for it. What problem
keeps coming up? Could improving an existing interaction solve it for
everyone? How would the change affect people who never use the feature?

Our test is still **Modern. Fluid. Sharp.** A popular addition can make
the desktop harder to navigate or slower to use. Sometimes the best
response to a request is a better default, and sometimes it is to decline.

Follow Linux conventions when they work well. If a familiar interaction
can be improved while preserving compatibility at a reasonable cost,
prefer that approach. When the two genuinely conflict, choose the better
experience and explain what users gain and what habits or workflows the
change may disrupt. This freedom applies to our own design choices. Other
desktop sessions must still be left alone.

## Foundations first

Every application depends on the compositor and shell for the basics of
daily use. Improvements to input latency, frame scheduling and window
management carry across the whole desktop. As Vela grows, give recurring
problems in these shared foundations priority over expanding the ecosystem.
For example, fix a stall people encounter every time they switch windows
before adding another application.

We are gradually reducing the KDE components required for a Vela session.
Take responsibility for a component when doing so improves integration,
reliability or control over the experience. Keep KDE applications welcome
and preserve interoperability as dependencies become optional.

**Qt remains our application toolkit.** We considered replacing it and
deferred that work indefinitely. It may never happen. Plan new work around
Qt and Qt Quick. Reducing dependencies on KDE does not require replacing
Qt.

### What makes an application part of Vela?

Over time we want Vela to cover the full range of everyday desktop tasks
with its own applications, from editing text and viewing photos to playing
music and monitoring the system. That ambition guides what we build toward.
It leaves us free to decide when each application is ready to join Vela.

Imagine adding a music player. Would it follow a theme change along with
the shell? Could someone find it from Start, control it with the desktop's
media keys and change its output through the same audio controls as every
other application? Those connections matter more than adding another
icon to the installer.

An application we ship also needs someone to maintain it through changes
to shared controls, translations, tests and releases. For a new desktop
component, discuss the need and review the design with the maintainer
before building it. Write down what it will share, what it will own and
which alternatives were ruled out. A useful standalone application can
remain an excellent choice for Vela users without joining the project.

The [roadmap](roadmap.md) tracks changing priorities. The question behind
each milestone stays the same. What will someone notice when they sit down
at their machine tomorrow?

## Further reading

- [Why Vela?](https://velade.org/blog/why-vela/) explains the motivation for building a desktop from the ground up.
- [Visual coherence](https://velade.org/blog/major-redesign-1/) and [supersampling](https://velade.org/blog/supersampling/) explore the details that make a design hold together.
- [The frame clock](https://velade.org/blog/frame-clock/) and [slow applications](https://velade.org/blog/slow-apps/) describe how the compositor keeps the session responsive.
- [Leaving alpha](https://velade.org/blog/leaving-alpha/) and [the second beta](https://velade.org/blog/vela-0-2/) document the early steps toward a complete desktop.
- [Building the renderer](https://velade.org/blog/own-renderer/) and [sound](https://velade.org/blog/sound/) illustrate two ways to work with existing Linux components.
- [How Vela gets built](https://velade.org/blog/not-vibecoding/) and [the scope of the project](https://velade.org/blog/bigger-than-it-looks/) explain design review and the responsibilities of shipping an application.
