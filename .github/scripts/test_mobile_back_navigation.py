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
                                r'if \(mobileApp\.shareCanCancel\)\s*mobileApp\.cancelPendingShare\(\)\s*return true\s*\}'
                                r'\s*if \(!manager\.searchExpanded\)\s*return false\s*'
                                r'manager\.closeSearch\(\)\s*Qt\.inputMethod\.hide\(\)\s*return true')

    def test_android_back_uses_same_safe_close_path_as_window_close(self):
        qml = MAIN.read_text(encoding="utf-8")
        self.assertRegex(
            qml,
            r'function navigateBack\(\)\s*\{\s*'
            r'if \(mobileApp\.sharePending\)\s*\{\s*'
            r'if \(mobileApp\.shareCanCancel\)\s*mobileApp\.cancelPendingShare\(\)\s*return\s*\}\s*'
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
        # After fullscreen, Back cancels a pending link or checkpoints
        # before returning through history. Only a normal close pops the page.
        self.assertRegex(
            editor,
            r'function closeEditor\(\)\s*\{\s*'
            r'if \(mobileApp\.fileImportBusy\)\s*\{\s*mobileApp\.cancelFileImport\(\)\s*return\s*\}\s*'
            r'if \(editorPane\.blockEditor\.mediaFullScreen\)\s*\{\s*'
            r'editorPane\.blockEditor\.exitMediaFullScreen\(\)\s*return\s*\}\s*'
            r'if \(mobileApp\.workspace\.loading\)\s*\{\s*'
            r'mobileApp\.workspace\.cancelPendingOpen\(\)\s*return\s*\}\s*'
            r'if \(mobileApp\.workspace\.hasPreviousNote\(\)\)\s*\{\s*'
            r'if \(checkpointEditor\(\)\)\s*mobileApp\.workspace\.returnToPreviousNote\(\)\s*return\s*\}\s*'
            r'if \(editorPane\.closeEditor\(\)\)\s*backRequested\(\)',
        )
        self.assertIn('closeHandler: function() { return mobileApp.closeCurrentNote() }', editor)


    def test_share_has_priority_over_recovery_and_preserves_existing_editor(self):
        main = MAIN.read_text(encoding="utf-8")
        app = (ROOT / "src/mobile/mobileapplication.cpp").read_text(encoding="utf-8")
        self.assertRegex(main, r'function handleActivation\(\)\s*\{\s*'
                               r'if \(startPendingShare\(\) \|\| mobileApp\.sharePending\)\s*return')
        self.assertRegex(main, r'if \(!closeForExternalNavigation\(\)\)\s*return false\s*'
                               r'if \(!mobileApp\.processPendingShareIntent\(\)\)\s*return false')
        self.assertRegex(app, r'void MobileApplication::offerRecovery\(\)\s*\{\s*'
                              r'if \(recoveryOffered_ \|\| recoveryRequestId_ \|\| sharePending_'
                              r' \|\| platformServices_->hasPendingShare\(\)')
        self.assertNotIn("recoverLastDraft(", app)

    def test_background_closes_through_the_draft_aware_path(self):
        main = MAIN.read_text(encoding="utf-8")
        app = (ROOT / "src/mobile/mobileapplication.cpp").read_text(encoding="utf-8")
        self.assertRegex(main, r'if \(mobileApp\.shouldCloseEditorOnBackground\(\)\)\s*\{'
                               r'[^}]*if \(window\.closeForExternalNavigation\(\)\)')
        self.assertIn("platformServices_->externalActivityPending()", app)
        self.assertIn("state == Qt::ApplicationInactive && platformServices_->screenLocked()", app)

    def test_background_drains_publications_before_stopping_storages(self):
        manifest = (ROOT / "src/mobile/android/AndroidManifest.xml").read_text(encoding="utf-8")
        self.assertRegex(manifest, r'android:name="android.app.background_running"\s+android:value="true"')
        app = (ROOT / "src/mobile/mobileapplication.cpp").read_text(encoding="utf-8")
        handler = app.split("void MobileApplication::updateBackgroundActivity()", 1)[1]
        handler = handler.split("bool MobileApplication::shouldCloseEditorOnBackground()", 1)[0]
        self.assertRegex(handler, r'if \(!drafts->suspendPublicationWhenIdle\(\)\)\s+return;')
        self.assertLess(handler.index("drafts->suspendPublicationWhenIdle()"),
                        handler.index("NoteManager::instance()->setBackgroundSuspended(true)"))
        self.assertLess(handler.index("NoteManager::instance()->setBackgroundSuspended(false)"),
                        handler.index("drafts->resumePublication()"))

    def test_pending_share_contains_descriptors_not_file_contents(self):
        header = (ROOT / "src/mobile/androidplatformservices.h").read_text(encoding="utf-8")
        descriptor = re.search(r"struct SharedInputFile \{(.*?)\n\};", header, re.S).group(1)
        self.assertIn("QUrl uri", descriptor)
        self.assertNotIn("QByteArray", descriptor)
        importer = (ROOT / "src/mobile/mobilemediaimporter.cpp").read_text(encoding="utf-8")
        self.assertIn("store->importSource(", importer)
        self.assertIn("store->referenceFile(", importer)
        self.assertIn("EditorPlatformBackend::fileImportChoice(", importer)
        self.assertRegex(importer, r'completion\(std::move\(files\), std::move\(error\), cancelled\);\s*emit changed\(\);')


if __name__ == "__main__":
    unittest.main()
