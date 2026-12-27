# Rack-style layered middleware pipeline with prepend, include, super, kwargs and public_send.
class RouteNotFound < StandardError
end

module TraceWrap
  def call(env, **opts)
    env['trace_depth'] = env['trace_depth'] + 1
    res = super(env, **opts)
    res[1]['X-Trace'] = env['trace_depth']
    res
  end
end

module HeaderHelper
  def add_header(headers, name, value)
    headers[name] = value
  end
end

class BaseMiddleware
  include HeaderHelper

  def initialize(app, label)
    @app = app
    @label = label
  end

  def call(env, **opts)
    @app.call(env, **opts)
  end
end

class RequestIdMiddleware < BaseMiddleware
  def call(env, **opts)
    env['HTTP_X_REQUEST_ID'] = 'req:' + env['id'].to_s
    res = super(env, **opts)
    add_header(res[1], 'X-Request-Id', env['HTTP_X_REQUEST_ID'])
    res
  end
end

class AuthMiddleware < BaseMiddleware
  def call(env, require_auth: false, **opts)
    token = env['HTTP_AUTHORIZATION']
    if require_auth && token == nil
      return [401, {'Content-Type' => 'text/plain'}, 'unauthorized']
    end
    if token == nil
      env['current_user'] = 'guest'
    else
      env['current_user'] = token
    end
    super(env, **opts)
  end
end

class ParamsMiddleware < BaseMiddleware
  def call(env, **opts)
    fmt = opts[:format]
    if fmt == nil
      fmt = 'html'
    end
    env['params'] = {:id => env['id'], :page => env['page'], :format => fmt}
    super(env, **opts)
  end
end

class TimingMiddleware < BaseMiddleware
  prepend TraceWrap

  def call(env, **opts)
    env['started'] = env['id'] * 3
    begin
      res = super(env, **opts)
      add_header(res[1], 'X-Timing', env['started'] + res[0])
      res
    ensure
      env['finished'] = true
    end
  end
end

class RescueMiddleware < BaseMiddleware
  def call(env, **opts)
    begin
      super(env, **opts)
    rescue RouteNotFound => err
      [404, {'Content-Type' => 'text/plain', 'X-Err' => err.message.bytesize}, 'missing']
    end
  end
end

class MetricsMiddleware < BaseMiddleware
  prepend TraceWrap

  def call(env, **opts)
    env['metrics_seen'] = env['metrics_seen'] + 1
    res = super(env, **opts)
    add_header(res[1], 'X-Metrics', env['metrics_seen'] + env['trace_depth'])
    res
  end
end

class BaseController
  def render_ok(body, status: 200, type: 'text/html')
    [status, {'Content-Type' => type, 'X-Len' => body.bytesize}, body]
  end

  def method_missing(name, *args)
    raise(RouteNotFound, name.to_s)
  end

  def respond_to_missing?(name, include_private = false)
    false
  end
end

class UsersController < BaseController
  def index(env, limit: 10)
    render_ok('users:' + env['current_user'] + ':' + (env['params'][:page] + limit).to_s)
  end

  def show(env, limit: 10)
    render_ok('user:' + env['params'][:id].to_s + ':' + env['params'][:format])
  end
end

class OrdersController < BaseController
  def index(env, limit: 10)
    render_ok('orders:' + (env['params'][:id] * 2 + limit).to_s, status: 200, type: 'application/json')
  end

  def create(env, limit: 10)
    render_ok('created:' + env['HTTP_HOST'], status: 201, type: 'application/json')
  end
end

class RouterApp
  def initialize
    @controllers = {'users' => UsersController.new, 'orders' => OrdersController.new}
  end

  def call(env, format: 'html', limit: 10)
    ctrl = @controllers[env['controller']]
    if ctrl == nil
      raise(RouteNotFound, 'no_ctrl')
    end
    action = env['action']
    if ctrl.respond_to?(action)
      ctrl.public_send(action, env, limit: limit)
    else
      ctrl.public_send(action, env)
    end
  end
end

s0 = RouterApp.new
s1 = RequestIdMiddleware.new(s0, 'req')
s2 = AuthMiddleware.new(s1, 'auth')
s3 = ParamsMiddleware.new(s2, 'params')
s4 = TimingMiddleware.new(s3, 'timing')
s5 = RescueMiddleware.new(s4, 'rescue')
PIPELINE = MetricsMiddleware.new(s5, 'metrics')

r0 = ['users', :index, 'alice', false, 'html']
r1 = ['users', :show, 'bob', true, 'json']
r2 = ['orders', :index, 'carol', true, 'json']
r3 = ['orders', :create, nil, true, 'json']
r4 = ['users', :missing_action, 'dave', false, 'html']
r5 = ['unknown', :index, 'eve', false, 'html']
ROUTES = [r0, r1, r2, r3, r4, r5]

# timed
checksum = 0
i = 0
while i < 800
  route = ROUTES[i % 6]
  if i % 2 == 0
    meth = 'GET'
  else
    meth = 'POST'
  end
  env = {'REQUEST_METHOD' => meth, 'PATH_INFO' => '/' + route[0], 'QUERY_STRING' => 'p=1', 'HTTP_HOST' => 'app.local'}
  env['HTTP_USER_AGENT'] = 'bench/1.0'
  env['HTTP_ACCEPT'] = '*/*'
  env['HTTP_AUTHORIZATION'] = route[2]
  env['SERVER_NAME'] = 'localhost'
  env['SERVER_PORT'] = 8080
  env['rack.version'] = 1
  env['controller'] = route[0]
  env['action'] = route[1]
  env['id'] = i
  env['page'] = i % 7
  env['trace_depth'] = 0
  env['metrics_seen'] = 0
  res = PIPELINE.call(env, require_auth: route[3], format: route[4], limit: 5 + (i % 11))
  status = res[0]
  headers = res[1]
  body = res[2]
  score = status + body.bytesize + headers.size
  if headers['X-Timing'] != nil
    score = score + headers['X-Timing']
  end
  if headers['X-Metrics'] != nil
    score = score + headers['X-Metrics']
  end
  if headers['X-Len'] != nil
    score = score + headers['X-Len']
  end
  fin = 0
  if env['finished']
    fin = 1
  end
  checksum = (checksum * 131 + score + fin) % 1000003
  i = i + 1
end
checksum
