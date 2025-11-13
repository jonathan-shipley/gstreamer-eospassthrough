project('eospassthrough', 'c', version: '0.1.0', default_options: ['c_std=c11'])

gst = dependency('gstreamer-1.0', version: '>=1.18')
glib = dependency('glib-2.0')

srcs = ['gsteospassthrough.c']

shared_module('gsteospassthrough',
  srcs,
  name_prefix : '',
  dependencies : [gst, glib],
  install : true,
  install_dir : join_paths(get_option('libdir'), 'gstreamer-1.0')
  )
