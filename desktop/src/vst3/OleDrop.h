#pragma once

#include <windows.h>
#include <objidl.h>

#include <string>

// Find an OLE IDropTarget registered on the root window or any descendant.
// On success returns true and stores the target window; *outDropTarget is an
// owned reference (AddRef'd) that the caller must Release.
bool oleFindDropTarget(HWND root, HWND& outTarget, IDropTarget** outDropTarget);

// Perform DragEnter/DragOver/Drop(/DragLeave) with a CF_HDROP data object.
bool oleDropFiles(HWND target, IDropTarget* dropTarget, const std::wstring& path);
bool oleDropFilesAt(HWND target, IDropTarget* dropTarget, const std::wstring& path, int clientX, int clientY);

// Human-readable listing of root + descendant windows with class, rect,
// visibility and drop-target presence. For diagnostics/logging.
std::string describeEditorWindows(HWND root);
