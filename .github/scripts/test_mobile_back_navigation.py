"""Protect Android Back navigation from regressing to activity backgrounding."""

from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
MAIN = ROOT / "src/mobile/Main.qml"
EDITOR = ROOT / "src/mobile/NoteEditorPage.qml"
ROOT_PAGE = ROOT / "src/mobile/RootPage.qml"
NOTES_PAGE = ROOT / "src/mobile/NotesPage.qml"


class AndroidBackNavigationTest(unittest.TestCase):
    def test_window_shortcut_handles_back_while_a_page_is_open(self):
        qml = MAIN.read_text(encoding="utf-8")
        self.assertRegex(
            qml,
            r'Shortcut\s*\{\s*sequences:\s*\["Back"\]\s*'
            r'enabled:\s*Qt\.platform\.os\s*===\s*"android"\s*&&\s*'
            r'window\.canNavigateBack\s*'
            r'onActivated:\s*window\.navigateBack\(\)',
        )
        self.assertNotIn("StandardKey.Back", qml)

    def test_root_search_consumes_back_before_leaving_activity(self):
        main = MAIN.read_text(encoding="utf-8")
        root = ROOT_PAGE.read_text(encoding="utf-8")
        notes = NOTES_PAGE.read_text(encoding="utf-8")
        self.assertIn("navigation.currentItem.canHandleBack", main)
        self.assertIn("canHandleBack: notesPage.canHandleBack", root)
        self.assertIn("return notesPage.handleBack()", root)
        self.assertIn("canHandleBack: shareMode || manager.searchExpanded", notes)
        self.assertRegex(notes, r'function handleBack\(\)\s*\{\s*'
                                r'if \(mobileApp\.sharePending\)\s*\{\s*'
                                r'if \(!mobileApp\.shareBusy\)\s*mobileApp\.cancelPendingShare\(\)\s*return true\s*\}'
                                r'\s*if \(!manager\.searchExpanded\)\s*return false\s*'
                                r'manager\.closeSearch\(\)\s*Qt\.inputMethod\.hide\(\)\s*return true')

    def test_android_back_uses_same_safe_close_path_as_window_close(self):
        qml = MAIN.read_text(encoding="utf-8")
        self.assertRegex(
            qml,
            r'function navigateBack\(\)\s*\{\s*'
            r'if \(mobileApp\.sharePending\)\s*\{\s*'
            r'if \(!mobileApp\.shareBusy\)\s*mobileApp\.cancelPendingShare\(\)\s*return\s*\}\s*'
            r'if \(backupDialog\.visible\)\s*\{\s*'
            r'if \(!mobileApp\.backupController\.busy\)\s*'
            r'backupDialog\.close\(\)\s*return\s*\}\s*'
            r'const page = navigation\.currentItem\s*'
            r'if \(page && typeof page\.handleBack === "function" && page\.handleBack\(\)\)\s*return\s*'
            r'if \(navigation\.depth <= 1\)\s*return\s*'
            r'if \(page && typeof page\.closeEditor === "function"\)\s*'
            r'page\.closeEditor\(\)\s*else\s*navigation\.pop\(\)',
        )
        self.assertRegex(
            qml,
            r'onClosing:\s*function\(close\)\s*\{\s*'
            r'if \(!window\.canNavigateBack\)\s*return\s*'
            r'close\.accepted = false\s*window\.navigateBack\(\)',
        )

        editor = EDITOR.read_text(encoding="utf-8")
        # Back dismisses fullscreen first. Closing the note still goes
        # through the draft-aware save path before popping the page.
        self.assertRegex(
            editor,
            r'function closeEditor\(\)\s*\{\s*'
            r'if \(editorPane\.blockEditor\.mediaFullScreen\)\s*\{\s*'
            r'editorPane\.blockEditor\.exitMediaFullScreen\(\)\s*return\s*\}\s*'
            r'if \(editorPane\.closeEditor\(\)\)\s*backRequested\(\)',
        )
        self.assertIn('closeHandler: function() { return mobileApp.closeCurrentNote() }', editor)


if __name__ == "__main__":
    unittest.main()
