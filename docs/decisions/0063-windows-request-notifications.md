# ADR-063 | Windows request notifications

Status: proposed for [#131](https://github.com/gabrielezed/kj-daw/issues/131).

**Context.** KJ ships as a ZIP without a Start menu shortcut. JUCE 8.0.13 does not forward balloon clicks from its Windows tray component. The review dialog must remain the only place to decide a request.

**Decision.** Use Shell_NotifyIconW with one temporary notification area icon per outstanding background alert. A lazy worker owns a message-only window, processes show and withdrawal commands and returns numeric click IDs. The JUCE thread retains the mapping to live requests and checks it after each live tick. The worker has no session access. No shell call runs under the queue lock or on the audio thread.

**Consequences.** Windows controls display and notification history. KJ requests dismissal and deletes the icon when the request ends. Suppression and delivery failures leave the normal review flow intact. The switch is a local presentation preference with no project operation, history entry, wire change or remote control. Reconsider registered toasts if packaging supplies an application identity or persistent notification history needs individual removal.

**Evidence.** [Policy tests](../../tests/unit/request_notifications.cpp) cover delivery decisions, text, withdrawal and late clicks. Native display, foreground activation and withdrawal still require Windows interaction checks.
