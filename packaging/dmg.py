import os
app = defines['app']
pkg = 'Rack Live Audio Loop.pkg'
files = [app, (defines['loop'], pkg)]
symlinks = {'Applications': '/Applications'}
icon = os.path.join(app,'Contents/Resources/AppIcon.icns')
background = defines['art']
icon_locations = {'Rack Live.app':(124,224),'Applications':(380,224),pkg:(636,224)}
window_rect = ((200,180),(768,438))
icon_size = 96
text_size = 14
format = 'UDZO'
default_view = 'icon-view'
show_status_bar = show_toolbar = show_pathbar = show_sidebar = False
size = '48M'
