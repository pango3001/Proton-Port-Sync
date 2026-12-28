' Runs proton-port-sync.exe with no visible console window.
' Used by the Task Scheduler entry so a --once tick does not flash a console
' every minute. Arguments are passed straight through.

Dim shell, dir, exePath, cmd, i
Set shell = CreateObject("WScript.Shell")
dir = Left(WScript.ScriptFullName, InStrRev(WScript.ScriptFullName, "\"))
exePath = dir & "proton-port-sync.exe"

cmd = """" & exePath & """"
For i = 0 To WScript.Arguments.Count - 1
    cmd = cmd & " " & WScript.Arguments(i)
Next

shell.Run cmd, 0, True
