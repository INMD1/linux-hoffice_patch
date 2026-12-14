"""한글 및 한워드의 보기 메뉴와 단축키를 복원한다."""
import re
from xml.etree import ElementTree

# Controls confirmed to work by the Xvfb quality gate.
FRAME_COUNTS = {
    b"WorkspacesButton": 2,
    b"DocInfoDlg": 1,
    b"ChangeTextButton": 2,
}
ENABLED_WORKSPACES = {
    b"hword_ws_find.xml",
    b"hword_ws_style.xml",
    b"hword_ws_objectselection.xml",
    b"hword_ws_shape.xml",
    b"common_ws_clipboard.xml",
}
HIDDEN_WORKSPACES = {
    b"hword_ws_trackchange.xml",
    b"hword_ws_restrictediting.xml",
    b"hword_ws_background.xml",
    b"hword_ws_translate.xml",
    b"common_ws_searchdic.xml",
    b"common_ws_chatbot.xml",
}
EMPTY_JADE_SOURCE = b' jade:source=""'
COLLAPSED = b' jade:visibility="collapse"'
WORKSPACE_COMMAND = (
    b'  <Command name="WorkspacesButton" caption="{IDS_Workspaces}"'
    b' largeImage="lg_workspaces.png" smallImage="sm_workspaces.png"'
    b' desc="{IDS_Workspaces_Desc}" help="/view/workwindow/workwindow.htm">\r\n'
    b'    <Button caption="{IDS_Workspaces}" image="{WorkspacesButton}">\r\n'
    b'      <WorkspaceList command="WorkspaceList" width="fill"/>\r\n'
    b'      <Separator/>\r\n'
    b'      <CommandItem command="CloseAllWorkspaces"/>\r\n'
    b'    </Button>\r\n'
    b'  </Command>\r\n'
)
WORKSPACE_MENU = (
    b'\t<ContextMenu id="IDC_HwdTaskWnd">\r\n'
    b'\t\t<WorkspaceList />\r\n'
    b'\t\t<Separator />\r\n'
    b'\t\t<CommandItem command="CloseAllWorkspaces" />\r\n'
    b'\t</ContextMenu>\r\n'
)


def reveal(path, data, counts):
    for command, expected in counts.items():
        pattern = rb'<CommandItem command="' + command + rb'"(?=[\s/>])[^>]*>'
        entries = re.findall(pattern, data)
        hidden = sum(entry.count(COLLAPSED) for entry in entries)
        visibility = sum(entry.count(b"jade:visibility") for entry in entries)
        if (len(entries) != expected or hidden not in (0, expected)
                or visibility != hidden
                or any(entry.count(COLLAPSED) > 1 for entry in entries)):
            raise ValueError(f"{path}: unexpected entries for {command.decode()} "
                             f"({len(entries)} total, {hidden} collapsed)")
        data = re.sub(pattern, lambda match: match[0].replace(COLLAPSED, b""), data)
    return data


def deduplicate_visibility(path, data, command, expected):
    prefix = b'<CommandItem command="' + command + b'"'
    single = prefix + COLLAPSED + b" />"
    duplicate = prefix + COLLAPSED * 2 + b" />"
    if (data.count(prefix) != expected or data.count(duplicate) > 1
            or data.count(single) + data.count(duplicate) != expected):
        raise ValueError(f"{path}: unexpected visibility for {command.decode()}")
    return data.replace(duplicate, single, 1)


def patch_workspaces(path, data):
    blocks = list(re.finditer(rb"<Workspace>(.*?)</Workspace>", data, re.DOTALL))
    if len(blocks) != 1:
        raise ValueError(f"{path}: expected one Workspace block")
    block = blocks[0]
    items = list(re.finditer(rb'<WorkspaceItem\b[^>]*>', block[1]))
    sources = set()
    for item in items:
        entry = re.fullmatch(
            rb'<WorkspaceItem source="([^"]+)"(?: mnemonic="F")?(?: jade:source="")? />',
            item[0],
        )
        if entry is None or entry[1] in sources:
            raise ValueError(f"{path}: unexpected WorkspaceItem {item[0]!r}")
        sources.add(entry[1])
    if sources != ENABLED_WORKSPACES | HIDDEN_WORKSPACES:
        raise ValueError(f"{path}: unexpected workspace sources")

    patched = block[1]
    # Replace from the end so earlier match offsets remain valid.
    for item in reversed(items):
        source = item[0].split(b'"', 2)[1]
        tag = item[0].replace(EMPTY_JADE_SOURCE, b"")
        if source in HIDDEN_WORKSPACES:
            tag = tag[:-3] + EMPTY_JADE_SOURCE + b" />"
        patched = patched[:item.start()] + tag + patched[item.end():]
    return data[:block.start(1)] + patched + data[block.end(1):]


def patch_frame(path, data, theme):
    if theme == "MS2016":
        data = deduplicate_visibility(path, data, b"TemplateDlg", 1)
        data = deduplicate_visibility(path, data, b"SpellingDlg", 2)
    return patch_workspaces(path, reveal(path, data, FRAME_COUNTS))


def patch_context_menus(path, data):
    data = deduplicate_visibility(path, data, b"ObjectPropertyDlg", 6)
    return insert_definition(path, data, b'id="IDC_HwdTaskWnd"',
                             WORKSPACE_MENU, b"</ContextMenus>")


def insert_definition(path, data, identity, definition, closing_tag):
    if data.count(closing_tag) != 1:
        raise ValueError(f"{path}: expected one {closing_tag.decode()}")
    if data.count(identity) == 0:
        return data.replace(closing_tag, definition + closing_tag)
    if data.count(identity) == 1 and data.count(definition + closing_tag) == 1:
        return data
    raise ValueError(f"{path}: unexpected definition for {identity.decode()}")


def validate_xml(path, data):
    namespace = b'xmlns="http://www.hancom.com/office/UxXml"'
    jade = b' xmlns:jade="http://www.hancom.com/office/UxXml/Jade/"'
    if data.count(namespace) != 1:
        raise ValueError(f"{path}: expected one UxXml root namespace")
    try:
        if b"xmlns:jade=" not in data:
            data = data.replace(namespace, namespace + jade, 1)
        ElementTree.fromstring(data)
    except ElementTree.ParseError as error:
        raise ValueError(f"{path}: {error}") from error


def patch_hwp_frame(path, data):
    return reveal(path, data, {b"WorkspacesButton": 2, b"SplitScreenButton": 2})


def patch_hwp_menu(path, data):
    root = b'<ContextMenus xmlns="http://www.hancom.com/office/UxXml">\n'
    menu = WORKSPACE_MENU.replace(b"IDC_HwdTaskWnd", b"IDC_HwpTaskWnd").replace(b"\r\n", b"\n")
    if data.count(root) != 1:
        raise ValueError(f"{path}: missing ContextMenus")
    if b'id="IDC_HwpTaskWnd"' in data:
        return data
    return data.replace(root, root + menu)


def patch_shortcuts(path, data, theme):
    if theme == "MS2016":
        old = b'command="ConvertKoreanDlg" modifiers="Ctrl+Alt" prevKey="F7"'
        return data.replace(old, old.replace(b"Ctrl+Alt", b"Alt"))
    # Ctrl+Q 다음 D 또는 I로 문서 정보를 여는 두 줄의 주석만 해제한다.
    pattern = (rb'(?m)^ +<!--(<Shortcut command="DocInfoDlg" [^>]+/>)\r\n'
               rb' +(<Shortcut command="DocInfoDlg" [^>]+/>)-->')
    return re.sub(pattern, rb'\t\t\1\r\n\t\t\2', data)


def patch(bin_dir):
    def update(path, transform, *args):
        data = transform(path, path.read_bytes(), *args)
        validate_xml(path, data)
        path.write_bytes(data)

    hwp = bin_dir / "UxXml/Hancom2016/Hwp"
    update(hwp / "hwp_frame.xml", patch_hwp_frame)
    update(hwp / "hwp_context_menus.xml", patch_hwp_menu)

    for theme in ("Hancom2016", "MS2016"):
        ux = bin_dir / "UxXml" / theme / "Hword"
        update(ux / "hword_frame.xml", patch_frame, theme)
        update(ux / "hword_commands.xml", insert_definition,
               b'name="WorkspacesButton"', WORKSPACE_COMMAND, b"</Commands>")
        update(ux / "hword_shortcuts.xml", patch_shortcuts, theme)

    update(bin_dir / "UxXml/Hancom2016/Hword/hword_context_menus.xml", patch_context_menus)
